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

namespace {

constexpr uint32_t kHttpOkMin = 200U;
constexpr uint32_t kHttpOkMax = 299U;
constexpr size_t kMaxPromiseJobsPerTurn = 1024U;
constexpr int kJsGlobalEvalFlags = JS_EVAL_TYPE_GLOBAL;
constexpr float kCanvasDefaultFontPx = 16.0F;
constexpr float kCanvasDefaultLineW = 1.0F;
constexpr size_t kComputedStyleBufSize = 32768U;
constexpr int kDomNodeTypeElement = 1;
constexpr int kDomNodeTypeAttribute = 2;
constexpr int kDomNodeTypeText = 3;
constexpr int kDomNodeTypeCdataSection = 4;
constexpr int kDomNodeTypeProcessingInstruction = 7;
constexpr int kDomNodeTypeComment = 8;
constexpr int kDomNodeTypeDocument = 9;
constexpr int kDomNodeTypeDocumentType = 10;
constexpr int kDomNodeTypeFragment = 11;
constexpr uint32_t kDocPosDisconnected = 1U;
constexpr uint32_t kDocPosPreceding = 2U;
constexpr uint32_t kDocPosFollowing = 4U;
constexpr uint32_t kDocPosContains = 8U;
constexpr uint32_t kDocPosContainedBy = 16U;
constexpr uint32_t kDocPosImplSpecific = 32U;
constexpr uint8_t kUtf8ContVal = 0x80U;
constexpr uint8_t kUtf8TwoByteMin = 0xC0U;
constexpr uint8_t kUtf8ThreeByteMin = 0xE0U;
constexpr uint8_t kUtf8FourByteMin = 0xF0U;
constexpr size_t kUtf8LeadByte = 1U;
constexpr size_t kUtf8ThreeByteLen = 3U;
constexpr size_t kUtf8FourByteLen = 4U;
constexpr uint32_t kUtf16BmpSurrogateUnits = 2U;
constexpr uint32_t kUtf16SingleUnit = 1U;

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
    bool destroying = false;
};

int quickjs_interrupt_handler(JSContext*, void* opaque) {
    auto* vm = static_cast<QuickJsVmState*>(opaque);
    if (vm == nullptr || !vm->has_eval_deadline) return 0;
    constexpr uint32_t kInterruptCheckMask = 0xFFU;
    if ((++vm->interrupt_ticks & kInterruptCheckMask) != 0U) return 0;
    return (std::chrono::steady_clock::now() > vm->eval_deadline) ? 1 : 0;
}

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

size_t utf8_to_utf16_len(std::string_view sv) noexcept {
    size_t u16 = 0U;
    size_t i = 0U;
    while (i < sv.size()) {
        const uint8_t b = static_cast<uint8_t>(sv[i]);
        if (b < kUtf8ContVal) {
            u16 += kUtf16SingleUnit;
            i += kUtf8LeadByte;
        } else if ((b & kUtf8ThreeByteMin) == kUtf8TwoByteMin) {
            u16 += kUtf16SingleUnit;
            i += (i + 2U <= sv.size()) ? 2U : (sv.size() - i);
        } else if ((b & kUtf8FourByteMin) == kUtf8ThreeByteMin) {
            u16 += kUtf16SingleUnit;
            i += (i + kUtf8ThreeByteLen <= sv.size()) ? kUtf8ThreeByteLen : (sv.size() - i);
        } else {
            u16 += kUtf16BmpSurrogateUnits;
            i += (i + kUtf8FourByteLen <= sv.size()) ? kUtf8FourByteLen : (sv.size() - i);
        }
    }
    return u16;
}

size_t utf16_to_utf8_offset(std::string_view sv, size_t target_u16, bool* out_ok) noexcept {
    size_t u16 = 0U;
    size_t i = 0U;
    while (i < sv.size() && u16 < target_u16) {
        const uint8_t b = static_cast<uint8_t>(sv[i]);
        if (b < kUtf8ContVal) {
            u16 += kUtf16SingleUnit;
            i += kUtf8LeadByte;
        } else if ((b & kUtf8ThreeByteMin) == kUtf8TwoByteMin) {
            u16 += kUtf16SingleUnit;
            i += (i + 2U <= sv.size()) ? 2U : (sv.size() - i);
        } else if ((b & kUtf8FourByteMin) == kUtf8ThreeByteMin) {
            u16 += kUtf16SingleUnit;
            i += (i + kUtf8ThreeByteLen <= sv.size()) ? kUtf8ThreeByteLen : (sv.size() - i);
        } else {
            if (u16 + kUtf16BmpSurrogateUnits > target_u16) {
                /* Target lies inside a surrogate pair; clamp to start of sequence or advance */
                break;
            }
            u16 += kUtf16BmpSurrogateUnits;
            i += (i + kUtf8FourByteLen <= sv.size()) ? kUtf8FourByteLen : (sv.size() - i);
        }
    }
    if (out_ok != nullptr) {
        const size_t total = utf8_to_utf16_len(sv);
        *out_ok = (target_u16 <= total);
    }
    return i;
}

DetachedNodeKey doc_node_key(const GravityDocument* doc, GravityNodeId node) noexcept {
    return DetachedNodeKey{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc)), node};
}

bool is_cdata_node(const QuickJsVmState* vm, const GravityDocument* doc, GravityNodeId node) noexcept {
    return vm != nullptr && doc != nullptr && node != GRAVITY_NODE_INVALID &&
           vm->cdata_nodes.contains(doc_node_key(doc, node));
}

bool is_detached_doc_xml(const QuickJsVmState* vm, const GravityDocument* doc) noexcept {
    return vm != nullptr && doc != nullptr && vm->xml_docs.contains(doc);
}

bool decode_utf8_cp(std::string_view s, size_t pos, uint32_t* out_cp, size_t* out_adv) noexcept {
    if (pos >= s.size()) return false;
    const unsigned char b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80U) { *out_cp = b0; *out_adv = 1U; return true; }
    if ((b0 & 0xE0U) == 0xC0U && pos + 1U < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[pos + 1U]);
        if ((b1 & 0xC0U) != 0x80U) return false;
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1FU) << 6U) | static_cast<uint32_t>(b1 & 0x3FU);
        if (cp < 0x80U) return false;
        *out_cp = cp; *out_adv = 2U; return true;
    }
    if ((b0 & 0xF0U) == 0xE0U && pos + 2U < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[pos + 1U]);
        const unsigned char b2 = static_cast<unsigned char>(s[pos + 2U]);
        if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) return false;
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0FU) << 12U) |
                            (static_cast<uint32_t>(b1 & 0x3FU) << 6U) |
                            static_cast<uint32_t>(b2 & 0x3FU);
        if (cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU)) return false;
        *out_cp = cp; *out_adv = 3U; return true;
    }
    if ((b0 & 0xF8U) == 0xF0U && pos + 3U < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[pos + 1U]);
        const unsigned char b2 = static_cast<unsigned char>(s[pos + 2U]);
        const unsigned char b3 = static_cast<unsigned char>(s[pos + 3U]);
        if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) return false;
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07U) << 18U) |
                            (static_cast<uint32_t>(b1 & 0x3FU) << 12U) |
                            (static_cast<uint32_t>(b2 & 0x3FU) << 6U) |
                            static_cast<uint32_t>(b3 & 0x3FU);
        if (cp < 0x10000U || cp > 0x10FFFFU) return false;
        *out_cp = cp; *out_adv = 4U; return true;
    }
    return false;
}

bool is_xml_name_start_cp(uint32_t cp) noexcept {
    return cp == ':' || cp == '_' || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
           (cp >= 0xC0U && cp <= 0xD6U) || (cp >= 0xD8U && cp <= 0xF6U) ||
           (cp >= 0xF8U && cp <= 0x2FFU) || (cp >= 0x370U && cp <= 0x37DU) ||
           (cp >= 0x37FU && cp <= 0x1FFFU) || (cp >= 0x200CU && cp <= 0x200DU) ||
           (cp >= 0x2070U && cp <= 0x218FU) || (cp >= 0x2C00U && cp <= 0x2FEFU) ||
           (cp >= 0x3001U && cp <= 0xD7FFU) || (cp >= 0xF900U && cp <= 0xFDCFU) ||
           (cp >= 0xFDF0U && cp <= 0xFFFDU) || (cp >= 0x10000U && cp <= 0xEFFFFU);
}

bool is_xml_name_char_cp(uint32_t cp) noexcept {
    return is_xml_name_start_cp(cp) || cp == '-' || cp == '.' || (cp >= '0' && cp <= '9') ||
           cp == 0xB7U || (cp >= 0x0300U && cp <= 0x036FU) || (cp >= 0x203FU && cp <= 0x2040U);
}

bool is_xml_name_utf8(std::string_view s) noexcept {
    if (s.empty()) return false;
    size_t pos = 0U;
    bool first = true;
    while (pos < s.size()) {
        uint32_t cp = 0U;
        size_t adv = 0U;
        if (!decode_utf8_cp(s, pos, &cp, &adv)) return false;
        if (first ? !is_xml_name_start_cp(cp) : !is_xml_name_char_cp(cp)) return false;
        first = false;
        pos += adv;
    }
    return true;
}

bool is_dom_ascii_ws(unsigned char c) noexcept {
    return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}

bool is_valid_dom_ns_prefix(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (const unsigned char ch : s) {
        if (ch == '\0' || is_dom_ascii_ws(ch) || ch == '/' || ch == '>') return false;
    }
    return true;
}

bool is_valid_dom_attr_local_name(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (const unsigned char ch : s) {
        if (ch == '\0' || is_dom_ascii_ws(ch) || ch == '/' || ch == '=' || ch == '>') return false;
    }
    return true;
}

bool is_valid_dom_elem_local_name(std::string_view s) noexcept {
    if (s.empty()) return false;
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if ((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z')) {
        for (const unsigned char ch : s) {
            if (ch == '\0' || is_dom_ascii_ws(ch) || ch == '/' || ch == '>') return false;
        }
        return true;
    }
    if (c0 == ':' || c0 == '_' || c0 >= 0x80U) {
        size_t pos = 0U;
        uint32_t cp = 0U;
        size_t adv = 0U;
        if (!decode_utf8_cp(s, pos, &cp, &adv)) return false;
        pos += adv;
        while (pos < s.size()) {
            if (!decode_utf8_cp(s, pos, &cp, &adv)) return false;
            const bool ascii_ok =
                (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
                (cp >= '0' && cp <= '9') || cp == '-' || cp == '.' || cp == ':' || cp == '_';
            if (cp < 0x80U && !ascii_ok) return false;
            pos += adv;
        }
        return true;
    }
    return false;
}

GravityNodeId clone_subtree_into(QuickJsVmState* vm,
                                 const GravityDocument* src,
                                 GravityNodeId snode,
                                 GravityDocument* dst,
                                 bool deep,
                                 std::vector<std::pair<GravityNodeId, GravityNodeId>>* out_map = nullptr) {
    if (src == nullptr || dst == nullptr || snode == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
    if (src == dst) {
        GravityNodeId out = GRAVITY_NODE_INVALID;
        if (gravity_dom_clone_node(dst, snode, deep, &out) == GRAVITY_OK) {
            if (vm != nullptr && is_cdata_node(vm, src, snode)) {
                vm->cdata_nodes.insert(doc_node_key(dst, out));
            }
            if (out_map != nullptr) out_map->push_back({snode, out});
            return out;
        }
        return GRAVITY_NODE_INVALID;
    }
    auto copy_single = [&](GravityNodeId sn) -> GravityNodeId {
        const GravityNodeKind k = gravity_dom_node_kind(src, sn);
        if (k == GRAVITY_NODE_ELEMENT) {
            const GravityNamespace ns = gravity_dom_node_namespace(src, sn);
            const GravityStrSpan sp = gravity_dom_node_tag_name(src, sn);
            GravityAtomTable* datoms = gravity_document_atoms(dst);
            const GravityAtom la = gravity_atom_intern(datoms, sp.data ? sp.data : "", sp.length);
            const GravityNodeId nel = gravity_dom_create_element(dst, ns, la);
            if (nel == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
            if (vm != nullptr) {
                const DetachedNodeKey sk = doc_node_key(src, sn);
                const DetachedNodeKey dk = doc_node_key(dst, nel);
                if (auto pit = vm->elem_prefixes.find(sk); pit != vm->elem_prefixes.end()) {
                    vm->elem_prefixes.emplace(dk, pit->second);
                }
                if (auto nit = vm->elem_custom_ns_uri.find(sk); nit != vm->elem_custom_ns_uri.end()) {
                    vm->elem_custom_ns_uri.emplace(dk, nit->second);
                }
            }
            const GravityAtomTable* satoms = gravity_document_atoms_const(src);
            const size_t ac = gravity_dom_element_attr_count(src, sn);
            for (size_t ai = 0U; ai < ac; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(src, sn, ai, &av)) continue;
                GravityAtom pfx = GRAVITY_ATOM_INVALID;
                if (av.prefix != GRAVITY_ATOM_INVALID && satoms != nullptr) {
                    const GravityStrSpan psp = gravity_atom_name(satoms, av.prefix);
                    if (psp.data && psp.length > 0U) pfx = gravity_atom_intern(datoms, psp.data, psp.length);
                }
                const GravityAtom nm = gravity_atom_intern(
                    datoms, av.name_str.data ? av.name_str.data : "", av.name_str.length);
                (void)gravity_dom_element_set_attr(
                    dst, nel, av.ns, pfx, nm, av.value.data ? av.value.data : "", av.value.length);
            }
            return nel;
        }
        if (k == GRAVITY_NODE_TEXT) {
            const GravityStrSpan tx = gravity_dom_node_text(src, sn);
            const GravityNodeId nt = gravity_dom_create_text(dst, tx.data ? tx.data : "", tx.length);
            if (nt != GRAVITY_NODE_INVALID && vm != nullptr) {
                const DetachedNodeKey sk = doc_node_key(src, sn);
                const DetachedNodeKey dk = doc_node_key(dst, nt);
                if (is_cdata_node(vm, src, sn)) vm->cdata_nodes.insert(dk);
                if (auto uit = vm->cdata_utf16.find(sk); uit != vm->cdata_utf16.end()) {
                    vm->cdata_utf16.emplace(dk, uit->second);
                }
            }
            return nt;
        }
        if (k == GRAVITY_NODE_COMMENT) {
            const GravityStrSpan tx = gravity_dom_node_text(src, sn);
            const GravityNodeId nc = gravity_dom_create_comment(dst, tx.data ? tx.data : "", tx.length);
            if (nc != GRAVITY_NODE_INVALID && vm != nullptr) {
                if (auto uit = vm->cdata_utf16.find(doc_node_key(src, sn)); uit != vm->cdata_utf16.end()) {
                    vm->cdata_utf16.emplace(doc_node_key(dst, nc), uit->second);
                }
            }
            return nc;
        }
        if (k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            GravityStrSpan tgt{}, dat{};
            (void)gravity_dom_pi_info(src, sn, &tgt, &dat);
            return gravity_dom_create_pi(
                dst, tgt.data ? tgt.data : "", tgt.length, dat.data ? dat.data : "", dat.length);
        }
        if (k == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            return gravity_dom_create_fragment(dst);
        }
        if (k == GRAVITY_NODE_DOCUMENT_TYPE) {
            GravityDoctypeView dv{};
            (void)gravity_dom_doctype_info(src, sn, &dv);
            return gravity_dom_create_doctype(dst, dv.name, dv.public_id, dv.system_id, dv.force_quirks);
        }
        return GRAVITY_NODE_INVALID;
    };
    const GravityNodeId root_copy = copy_single(snode);
    if (root_copy == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
    if (out_map != nullptr) out_map->push_back({snode, root_copy});
    std::vector<std::pair<GravityNodeId, GravityNodeId>> stk;
    auto copy_clonable_shadow = [&](GravityNodeId sn, GravityNodeId dn) {
        const GravityNodeId s_sr = gravity_dom_shadow_root(src, sn);
        if (s_sr != GRAVITY_NODE_INVALID && gravity_dom_shadow_is_clonable(src, s_sr)) {
            const GravityNodeId d_sr =
                gravity_dom_attach_shadow(dst, dn, gravity_dom_shadow_mode(src, s_sr));
            if (d_sr != GRAVITY_NODE_INVALID) {
                (void)gravity_dom_shadow_set_clonable(dst, d_sr, true);
                if (gravity_dom_shadow_is_manual_slotting(src, s_sr)) {
                    (void)gravity_dom_shadow_set_manual_slotting(dst, d_sr, true);
                }
                if (deep) stk.push_back({s_sr, d_sr});
            }
        }
    };
    copy_clonable_shadow(snode, root_copy);
    if (!deep) return root_copy;
    stk.push_back({snode, root_copy});
    while (!stk.empty()) {
        const auto cur = stk.back();
        stk.pop_back();
        for (GravityNodeId ch = gravity_dom_node_first_child(src, cur.first);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(src, ch)) {
            const GravityNodeId cpy = copy_single(ch);
            if (cpy != GRAVITY_NODE_INVALID) {
                (void)gravity_dom_append_child(dst, cur.second, cpy);
                if (out_map != nullptr) out_map->push_back({ch, cpy});
                stk.push_back({ch, cpy});
                copy_clonable_shadow(ch, cpy);
            }
        }
    }
    return root_copy;
}

void record_js_exception(QuickJsVmState* vm);
void report_uncaught_js_exception(QuickJsVmState* vm, JSValueConst origin_obj = JS_UNDEFINED);
bool is_node_connected_doc(const GravityDocument* doc, GravityNodeId node) noexcept;
GravityStatus eval_with_flags(void* raw_vm,
                              const char* source_utf8,
                              size_t source_len,
                              const char* source_url,
                              int eval_flags);
GravityDocument* get_host_doc(QuickJsVmState* vm) noexcept;
std::string collect_child_text_content(const GravityDocument* doc, GravityNodeId node);
bool elem_get_attr_ci(const GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      GravityStrSpan* out);

bool is_executable_inline_script(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT ||
        gravity_dom_node_namespace(doc, node) != GRAVITY_NS_HTML ||
        gravity_dom_node_local_name(doc, node) != GRAVITY_ATOM_SCRIPT) {
        return false;
    }
    for (GravityNodeId p = node; p != GRAVITY_NODE_INVALID;) {
        if (gravity_dom_node_kind(doc, p) == GRAVITY_NODE_DOCUMENT_FRAGMENT &&
            gravity_dom_node_parent(doc, p) == GRAVITY_NODE_INVALID) {
            return false;
        }
        p = (gravity_dom_node_kind(doc, p) == GRAVITY_NODE_SHADOW_ROOT)
                ? gravity_dom_shadow_host(doc, p)
                : gravity_dom_node_parent(doc, p);
    }
    GravityStrSpan src_sp{};
    if (elem_get_attr_ci(doc, node, "src", &src_sp)) return false;
    GravityStrSpan type_sp{};
    if (elem_get_attr_ci(doc, node, "type", &type_sp) && type_sp.data != nullptr && type_sp.length > 0U) {
        const std::string_view ts(type_sp.data, type_sp.length);
        auto eq_ci = [](std::string_view a, std::string_view b) {
            return a.size() == b.size() &&
                   std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                       return std::tolower(static_cast<unsigned char>(x)) ==
                              std::tolower(static_cast<unsigned char>(y));
                   });
        };
        if (!eq_ci(ts, "text/javascript") && !eq_ci(ts, "application/javascript") &&
            !eq_ci(ts, "text/ecmascript") && !eq_ci(ts, "application/ecmascript")) {
            return false;
        }
    }
    return true;
}

static uint64_t doc_realm_id(const QuickJsVmState* vm, const GravityDocument* doc) noexcept;

void maybe_run_inline_script(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId nid) {
    if (vm == nullptr || doc == nullptr || vm->destroying ||
        !is_executable_inline_script(doc, nid) || !is_node_connected_doc(doc, nid) ||
        gravity_dom_is_script_started(doc, nid)) {
        return;
    }
    const DetachedNodeKey sk = doc_node_key(doc, nid);
    if (vm->started_scripts.contains(sk)) return;
    const std::string code = collect_child_text_content(doc, nid);
    if (code.empty()) return;
    vm->started_scripts.insert(sk);
    gravity_dom_mark_script_started(doc, nid);
    vm->script_exec_stack.push_back(nid);
    const uint64_t rid = doc_realm_id(vm, doc);
    if (rid != 0ULL) {
        auto wit = vm->realm_wins_by_id.find(rid);
        if (wit != vm->realm_wins_by_id.end() && !JS_IsUndefined(wit->second)) {
            JSValue glob = JS_GetGlobalObject(vm->ctx);
            JS_SetPropertyStr(vm->ctx, glob, "_gravityExecWin", JS_DupValue(vm->ctx, wit->second));
            JS_FreeValue(vm->ctx, glob);
            std::string wrapped = "(function(){ with(globalThis._gravityExecWin){ ";
            wrapped.append(code);
            wrapped.append("\n} }).call(globalThis._gravityExecWin);");
            (void)eval_with_flags(vm, wrapped.data(), wrapped.size(), "<dynamic-frame-script>",
                                  JS_EVAL_TYPE_GLOBAL);
            JSValue g2 = JS_GetGlobalObject(vm->ctx);
            JS_SetPropertyStr(vm->ctx, g2, "_gravityExecWin", JS_UNDEFINED);
            JS_FreeValue(vm->ctx, g2);
            vm->script_exec_stack.pop_back();
            return;
        }
    }
    (void)eval_with_flags(vm, code.data(), code.size(), "<dynamic-script>", JS_EVAL_TYPE_GLOBAL);
    vm->script_exec_stack.pop_back();
}

static uint64_t doc_realm_id(const QuickJsVmState* vm, const GravityDocument* doc) noexcept {
    if (vm == nullptr || doc == nullptr) return 0ULL;
    auto it = vm->doc_default_realm_id.find(doc);
    return (it != vm->doc_default_realm_id.end()) ? it->second : 0ULL;
}

static uint64_t node_realm_id(const QuickJsVmState* vm, const GravityDocument* doc, GravityNodeId node) noexcept {
    if (vm == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID) return 0ULL;
    auto it = vm->node_creation_realm_id.find(doc_node_key(doc, node));
    if (it != vm->node_creation_realm_id.end()) return it->second;
    return doc_realm_id(vm, doc);
}

static std::unordered_map<std::string, JsCustomElementDef>& custom_registry_for_realm(
    QuickJsVmState* vm,
    uint64_t realm_id) {
    return (realm_id == 0ULL) ? vm->custom_elements : vm->scoped_custom_elements[realm_id];
}

static const char* html_iface_name_for_tag(std::string_view tag) noexcept {
    struct TagIfaceMap { const char* tag; const char* iface; };
    static constexpr TagIfaceMap kMap[] = {
        {"a", "HTMLAnchorElement"},          {"area", "HTMLAreaElement"},
        {"audio", "HTMLAudioElement"},       {"base", "HTMLBaseElement"},
        {"blockquote", "HTMLQuoteElement"},  {"body", "HTMLBodyElement"},
        {"br", "HTMLBRElement"},             {"button", "HTMLButtonElement"},
        {"canvas", "HTMLCanvasElement"},     {"caption", "HTMLTableCaptionElement"},
        {"col", "HTMLTableColElement"},      {"colgroup", "HTMLTableColElement"},
        {"data", "HTMLDataElement"},         {"datalist", "HTMLDataListElement"},
        {"del", "HTMLModElement"},           {"details", "HTMLDetailsElement"},
        {"dialog", "HTMLDialogElement"},     {"dir", "HTMLDirectoryElement"},
        {"div", "HTMLDivElement"},           {"dl", "HTMLDListElement"},
        {"embed", "HTMLEmbedElement"},       {"fieldset", "HTMLFieldSetElement"},
        {"font", "HTMLFontElement"},         {"form", "HTMLFormElement"},
        {"frame", "HTMLFrameElement"},       {"frameset", "HTMLFrameSetElement"},
        {"h1", "HTMLHeadingElement"},        {"h2", "HTMLHeadingElement"},
        {"h3", "HTMLHeadingElement"},        {"h4", "HTMLHeadingElement"},
        {"h5", "HTMLHeadingElement"},        {"h6", "HTMLHeadingElement"},
        {"head", "HTMLHeadElement"},         {"hr", "HTMLHRElement"},
        {"html", "HTMLHtmlElement"},         {"iframe", "HTMLIFrameElement"},
        {"img", "HTMLImageElement"},         {"input", "HTMLInputElement"},
        {"ins", "HTMLModElement"},           {"label", "HTMLLabelElement"},
        {"legend", "HTMLLegendElement"},     {"li", "HTMLLIElement"},
        {"link", "HTMLLinkElement"},         {"map", "HTMLMapElement"},
        {"meta", "HTMLMetaElement"},         {"meter", "HTMLMeterElement"},
        {"object", "HTMLObjectElement"},     {"ol", "HTMLOListElement"},
        {"optgroup", "HTMLOptGroupElement"}, {"option", "HTMLOptionElement"},
        {"output", "HTMLOutputElement"},     {"p", "HTMLParagraphElement"},
        {"param", "HTMLParamElement"},       {"picture", "HTMLPictureElement"},
        {"pre", "HTMLPreElement"},           {"progress", "HTMLProgressElement"},
        {"q", "HTMLQuoteElement"},           {"script", "HTMLScriptElement"},
        {"select", "HTMLSelectElement"},     {"slot", "HTMLSlotElement"},
        {"source", "HTMLSourceElement"},     {"span", "HTMLSpanElement"},
        {"style", "HTMLStyleElement"},       {"table", "HTMLTableElement"},
        {"tbody", "HTMLTableSectionElement"},{"td", "HTMLTableCellElement"},
        {"template", "HTMLTemplateElement"}, {"textarea", "HTMLTextAreaElement"},
        {"tfoot", "HTMLTableSectionElement"},{"th", "HTMLTableCellElement"},
        {"thead", "HTMLTableSectionElement"},{"time", "HTMLTimeElement"},
        {"title", "HTMLTitleElement"},       {"tr", "HTMLTableRowElement"},
        {"track", "HTMLTrackElement"},       {"ul", "HTMLUListElement"},
        {"video", "HTMLVideoElement"},
    };
    for (const auto& e : kMap) {
        if (tag == e.tag) return e.iface;
    }
    return nullptr;
}

static bool lookup_realm_proto(JSContext* ctx, QuickJsVmState* vm, uint64_t rid, const char* ctor_name, JSValue* out_proto) {
    if (rid == 0ULL || vm == nullptr) return false;
    auto it = vm->realm_wins_by_id.find(rid);
    if (it == vm->realm_wins_by_id.end() || JS_IsUndefined(it->second)) return false;
    JSValue ctor = JS_GetPropertyStr(ctx, it->second, ctor_name);
    if (JS_IsUndefined(ctor) || JS_IsException(ctor)) {
        JS_FreeValue(ctx, ctor);
        return false;
    }
    JSValue pr = JS_GetPropertyStr(ctx, ctor, "prototype");
    JS_FreeValue(ctx, ctor);
    if (JS_IsObject(pr)) {
        *out_proto = pr;
        return true;
    }
    JS_FreeValue(ctx, pr);
    return false;
}

void assign_element_proto(JSContext* ctx,
                          QuickJsVmState* vm,
                          GravityDocument* doc,
                          GravityNodeId node,
                          JSValue obj) {
    if (vm == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID) return;
    const uint64_t rid = node_realm_id(vm, doc, node);
    const GravityNodeKind nk = gravity_dom_node_kind(doc, node);
    if (nk != GRAVITY_NODE_ELEMENT) {
        const char* rctor = nullptr;
        JSValue p = JS_UNDEFINED;
        if (nk == GRAVITY_NODE_TEXT) {
            const bool cd = is_cdata_node(vm, doc, node);
            rctor = cd ? "CDATASection" : "Text";
            p = cd ? vm->cdata_proto : vm->text_proto;
        } else if (nk == GRAVITY_NODE_COMMENT) {
            rctor = "Comment";
            p = vm->comment_proto;
        } else if (nk == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            rctor = "DocumentFragment";
            p = vm->frag_proto;
        } else if (nk == GRAVITY_NODE_SHADOW_ROOT) {
            rctor = "ShadowRoot";
            p = !JS_IsUndefined(vm->shadow_root_proto) ? vm->shadow_root_proto : vm->frag_proto;
        } else if (nk == GRAVITY_NODE_DOCUMENT_TYPE) {
            rctor = "DocumentType";
            p = vm->doctype_proto;
        } else if (nk == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            rctor = "ProcessingInstruction";
            p = vm->pi_proto;
        }
        JSValue rp = JS_UNDEFINED;
        if (rid != 0ULL && rctor != nullptr && lookup_realm_proto(ctx, vm, rid, rctor, &rp)) {
            (void)JS_SetPrototype(ctx, obj, rp);
            JS_FreeValue(ctx, rp);
            return;
        }
        if (!JS_IsUndefined(p)) (void)JS_SetPrototype(ctx, obj, p);
        return;
    }
    const GravityNamespace ns = gravity_dom_node_namespace(doc, node);
    if (ns == GRAVITY_NS_SVG) {
        JSValue rp = JS_UNDEFINED;
        if (rid != 0ULL && lookup_realm_proto(ctx, vm, rid, "SVGElement", &rp)) {
            (void)JS_SetPrototype(ctx, obj, rp);
            JS_FreeValue(ctx, rp);
            return;
        }
        if (!JS_IsUndefined(vm->svg_elem_proto)) (void)JS_SetPrototype(ctx, obj, vm->svg_elem_proto);
        return;
    }
    if (ns != GRAVITY_NS_HTML) {
        if (rid != 0ULL) {
            JSValue rp = JS_UNDEFINED;
            if (lookup_realm_proto(ctx, vm, rid, "Element", &rp)) {
                (void)JS_SetPrototype(ctx, obj, rp);
                JS_FreeValue(ctx, rp);
                return;
            }
        }
        if (!JS_IsUndefined(vm->elem_proto)) (void)JS_SetPrototype(ctx, obj, vm->elem_proto);
        return;
    }
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    const std::string_view tag(sp.data != nullptr ? sp.data : "", sp.length);
    if (rid != 0ULL) {
        const char* rctor = html_iface_name_for_tag(tag);
        if (rctor != nullptr) {
            JSValue rp = JS_UNDEFINED;
            if (lookup_realm_proto(ctx, vm, rid, rctor, &rp)) {
                (void)JS_SetPrototype(ctx, obj, rp);
                JS_FreeValue(ctx, rp);
                return;
            }
        }
    }
    if (tag == "body" && !JS_IsUndefined(vm->html_body_proto)) {
        (void)JS_SetPrototype(ctx, obj, vm->html_body_proto);
        return;
    }
    if (!vm->html_tag_protos.empty()) {
        const auto pit = vm->html_tag_protos.find(std::string(tag));
        if (pit != vm->html_tag_protos.end() && !JS_IsUndefined(pit->second)) {
            (void)JS_SetPrototype(ctx, obj, pit->second);
            return;
        }
    }
    static constexpr std::string_view kKnownHtmlTags[] = {
        "a",          "abbr",       "address",  "area",       "article",  "aside",    "audio",
        "b",          "base",       "bdi",      "bdo",        "blockquote","body",    "br",
        "button",     "canvas",     "caption",  "cite",       "code",     "col",      "colgroup",
        "data",       "datalist",   "dd",       "del",        "details",  "dfn",      "dialog",   "dir",      "div",      "dl",       "dt",       "em",
        "embed",    "fieldset", "figcaption","figure",  "font",     "footer",   "form",     "frame",
        "h1",       "h2",       "h3",       "h4",       "h5",       "h6",       "head",     "header",
        "hgroup",   "hr",       "html",     "i",        "iframe",   "img",      "input",    "ins",
        "kbd",      "label",    "legend",   "li",       "link",     "main",     "map",      "mark",
        "menu",     "meta",     "meter",    "nav",      "noscript", "object",   "ol",       "optgroup",
        "option",   "output",   "p",        "param",    "picture",  "pre",      "progress", "q",
        "rp",         "rt",         "ruby",     "s",          "samp",     "script",   "search",
        "section",    "select",     "slot",     "small",      "source",   "span",     "strong",
        "style",      "sub",        "summary",  "sup",        "table",    "tbody",    "td",
        "template",   "textarea",   "tfoot",    "th",         "thead",    "time",     "title",
        "tr",         "track",      "u",        "ul",         "var",      "video",    "wbr",
    };
    const bool known = std::binary_search(std::begin(kKnownHtmlTags), std::end(kKnownHtmlTags), tag);
    const bool maybe_custom = (!known && tag.find('-') != std::string_view::npos);
    if (rid != 0ULL) {
        JSValue rp = JS_UNDEFINED;
        if (lookup_realm_proto(ctx, vm, rid, (known || maybe_custom) ? "HTMLElement" : "HTMLUnknownElement", &rp)) {
            (void)JS_SetPrototype(ctx, obj, rp);
            JS_FreeValue(ctx, rp);
            return;
        }
    }
    JSValue target_proto =
        (known || maybe_custom) ? vm->html_elem_proto : vm->html_unknown_proto;
    if (!JS_IsUndefined(target_proto)) (void)JS_SetPrototype(ctx, obj, target_proto);
}

JSValue make_element_js(JSContext* ctx, GravityNodeId node) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    if (auto wit = vm->custom_wrappers.find(node); wit != vm->custom_wrappers.end()) {
        return JS_DupValue(ctx, wit->second);
    }
    if (auto dit = vm->detached_wrappers.find(DetachedNodeKey{0ULL, node});
        dit != vm->detached_wrappers.end()) {
        return JS_DupValue(ctx, dit->second);
    }
    JSValue obj = JS_NewObjectClass(ctx, vm->element_class_id);
    if (JS_IsException(obj)) return obj;
    JS_SetOpaque(obj, encode_node_opaque(node));
    assign_element_proto(ctx, vm, get_host_doc(vm), node, obj);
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

static bool invoke_custom_reaction_ex(QuickJsVmState* vm,
                                      GravityDocument* doc,
                                      GravityNodeId node,
                                      const char* method_name,
                                      int argc,
                                      JSValueConst* argv) {
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying || node == GRAVITY_NODE_INVALID) {
        return false;
    }
    JSContext* ctx = vm->ctx;
    JSValue wrapper = JS_UNDEFINED;
    if (doc == nullptr || doc == get_host_doc(vm)) {
        if (auto wit = vm->custom_wrappers.find(node); wit != vm->custom_wrappers.end()) {
            wrapper = JS_DupValue(ctx, wit->second);
        } else if (auto dit = vm->detached_wrappers.find(DetachedNodeKey{0ULL, node});
                   dit != vm->detached_wrappers.end()) {
            wrapper = JS_DupValue(ctx, dit->second);
        }
    }
    if (JS_IsUndefined(wrapper) && doc != nullptr) {
        const uint64_t cid = doc_realm_id(vm, doc);
        if (cid != 0ULL) {
            if (auto dit = vm->detached_wrappers.find(DetachedNodeKey{cid, node});
                dit != vm->detached_wrappers.end()) {
                wrapper = JS_DupValue(ctx, dit->second);
            }
        }
    }
    if (JS_IsUndefined(wrapper)) return false;
    JSValue fn = JS_GetPropertyStr(ctx, wrapper, method_name);
    bool called = false;
    if (JS_IsFunction(ctx, fn)) {
        called = true;
        JSValue r = JS_Call(ctx, fn, wrapper, argc, argv);
        if (JS_IsException(r)) record_js_exception(vm);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, wrapper);
    return called;
}

void invoke_custom_reaction(QuickJsVmState* vm,
                            GravityNodeId node,
                            const char* method_name,
                            int argc,
                            JSValueConst* argv) {
    (void)invoke_custom_reaction_ex(vm, get_host_doc(vm), node, method_name, argc, argv);
}

JSValue make_doc_node_js(JSContext* ctx,
                         GravityDocument* doc,
                         const std::shared_ptr<DetachedDocRc>& rc,
                         GravityNodeId node);

void upgrade_node_if_custom(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId node) {
    if (vm == nullptr || vm->ctx == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return;
    }
    const uint64_t reg_id = doc_realm_id(vm, doc);
    auto& reg = custom_registry_for_realm(vm, reg_id);
    if (reg.empty()) return;
    const DetachedNodeKey ukey{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc)), node};
    if (vm->upgraded_custom_nodes.contains(ukey)) return;
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    if (sp.data == nullptr || sp.length == 0U) return;
    std::string tag_low(sp.data, sp.length);
    for (char& ch : tag_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto it = reg.find(tag_low);
    if (it == reg.end() || JS_IsUndefined(it->second.ctor)) return;

    JSContext* ctx = vm->ctx;
    std::shared_ptr<DetachedDocRc> rc;
    for (const auto& ikv : vm->iframe_doc_wrappers) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(ikv.second, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr && dw->rc->doc == doc) {
                rc = dw->rc;
                break;
            }
        }
    }

    JSValue raw = JS_UNDEFINED;
    if (rc != nullptr) {
        raw = make_doc_node_js(ctx, doc, rc, node);
    } else if (auto wit = vm->custom_wrappers.find(node); wit != vm->custom_wrappers.end()) {
        raw = JS_DupValue(ctx, wit->second);
    } else if (doc == get_host_doc(vm)) {
        raw = JS_NewObjectClass(ctx, vm->element_class_id);
        if (JS_IsException(raw)) {
            record_js_exception(vm);
            return;
        }
        JS_SetOpaque(raw, encode_node_opaque(node));
        vm->custom_wrappers[node] = JS_DupValue(ctx, raw);
    } else {
        return;
    }
    vm->upgraded_custom_nodes.insert(ukey);
    gravity_dom_set_custom_defined(doc, node, true);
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

void run_post_insertion_steps(QuickJsVmState* vm,
                              GravityDocument* doc,
                              const std::vector<GravityNodeId>& root_nodes,
                              bool connected_tree) {
    if (vm == nullptr || doc == nullptr || root_nodes.empty()) return;
    const bool has_ce = !vm->custom_elements.empty() || !vm->scoped_custom_elements.empty();
    std::vector<GravityNodeId> order;
    std::vector<GravityNodeId> stk;
    std::vector<GravityNodeId> kids;
    for (size_t i = root_nodes.size(); i > 0U; --i) {
        if (root_nodes[i - 1U] != GRAVITY_NODE_INVALID) stk.push_back(root_nodes[i - 1U]);
    }
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        const GravityNodeKind nk = gravity_dom_node_kind(doc, nid);
        if (nk == GRAVITY_NODE_ELEMENT) {
            bool interesting = has_ce;
            if (connected_tree && gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML) {
                const GravityAtom ln = gravity_dom_node_local_name(doc, nid);
                if (ln == GRAVITY_ATOM_IFRAME ||
                    gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, nid), {"frame", 5U})) {
                    vm->pending_iframe_post_connect.insert(nid);
                    interesting = true;
                } else if (ln == GRAVITY_ATOM_META || ln == GRAVITY_ATOM_LINK) {
                    gravity_dom_set_post_insert_deferred(doc, nid, true);
                    interesting = true;
                } else if (ln == GRAVITY_ATOM_SCRIPT) {
                    interesting = true;
                }
            }
            if (interesting) order.push_back(nid);
            const GravityNodeId sr = gravity_dom_shadow_root(doc, nid);
            if (sr != GRAVITY_NODE_INVALID) stk.push_back(sr);
        }
        const GravityNodeId first_c = gravity_dom_node_first_child(doc, nid);
        if (first_c != GRAVITY_NODE_INVALID) {
            kids.clear();
            for (GravityNodeId c = first_c;
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                kids.push_back(c);
            }
            for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
        }
    }
    for (const GravityNodeId nid : order) {
        const bool still_conn = is_node_connected_doc(doc, nid);
        if (connected_tree && !still_conn) {
            vm->pending_iframe_post_connect.erase(nid);
            gravity_dom_set_post_insert_deferred(doc, nid, false);
            continue;
        }
        if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT) continue;
        if (!vm->custom_elements.empty() || !vm->scoped_custom_elements.empty()) {
            if (connected_tree) upgrade_node_if_custom(vm, doc, nid);
            (void)invoke_custom_reaction_ex(
                vm, doc, nid, connected_tree ? "connectedCallback" : "disconnectedCallback", 0, nullptr);
        }
        if (connected_tree && gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML) {
            const GravityAtom ln = gravity_dom_node_local_name(doc, nid);
            if (ln == GRAVITY_ATOM_SCRIPT) {
                maybe_run_inline_script(vm, doc, nid);
            } else if (ln == GRAVITY_ATOM_IFRAME ||
                       gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, nid), {"frame", 5U})) {
                vm->pending_iframe_post_connect.erase(nid);
                if (is_node_connected_doc(doc, nid) && vm->host.get_iframe_document != nullptr) {
                    (void)vm->host.get_iframe_document(nid, vm->host.host_ctx);
                }
            } else if (ln == GRAVITY_ATOM_META || ln == GRAVITY_ATOM_LINK) {
                gravity_dom_set_post_insert_deferred(doc, nid, false);
                gravity_dom_mark_dirty(doc, gravity_document_root(doc),
                                       GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
            }
        }
    }
}

void notify_subtree_connection(QuickJsVmState* vm,
                               GravityDocument* doc,
                               GravityNodeId root_node,
                               bool connected) {
    if (root_node == GRAVITY_NODE_INVALID) return;
    run_post_insertion_steps(vm, doc, std::vector<GravityNodeId>{root_node}, connected);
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

void report_uncaught_js_exception(QuickJsVmState* vm, JSValueConst origin_obj) {
    if (vm == nullptr || vm->ctx == nullptr) return;
    JSContext* ctx = vm->ctx;
    JSValue exc = JS_GetException(ctx);
    const char* msg = JS_ToCString(ctx, exc);
    std::string msg_s = (msg != nullptr) ? std::string(msg) : std::string("Uncaught exception");
    if (msg != nullptr) JS_FreeCString(ctx, msg);
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue rfn = JS_GetPropertyStr(ctx, g, "_gravityReportError");
    if (JS_IsFunction(ctx, rfn)) {
        JSValueConst args[3] = {
            exc,
            JS_NewStringLen(ctx, msg_s.data(), msg_s.size()),
            JS_IsUndefined(origin_obj) ? JS_UNDEFINED : origin_obj};
        JSValue rr = JS_Call(ctx, rfn, g, 3, const_cast<JSValue*>(args));
        JS_FreeValue(ctx, rr);
        JS_FreeValue(ctx, const_cast<JSValue&>(args[1]));
    }
    JS_FreeValue(ctx, rfn);
    JS_FreeValue(ctx, g);
    JS_FreeValue(ctx, exc);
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

GravityNodeId resolve_doc_node(QuickJsVmState* vm,
                               JSValueConst val,
                               GravityDocument** out_doc,
                               std::shared_ptr<DetachedDocRc>* out_rc = nullptr) noexcept {
    if (vm == nullptr) return GRAVITY_NODE_INVALID;
    if (void* p = JS_GetOpaque(val, vm->element_class_id)) {
        const void* ptr = JS_VALUE_GET_PTR(val);
        if (auto ait = vm->adopted_host_elems.find(ptr);
            ait != vm->adopted_host_elems.end() && ait->second.first != nullptr &&
            ait->second.first->doc != nullptr) {
            if (out_doc != nullptr) *out_doc = ait->second.first->doc;
            if (out_rc != nullptr) *out_rc = ait->second.first;
            return ait->second.second;
        }
        if (out_doc != nullptr) *out_doc = get_host_doc(vm);
        if (out_rc != nullptr) out_rc->reset();
        return static_cast<GravityNodeId>(reinterpret_cast<uintptr_t>(p) - 1U);
    }
    if (auto* ew = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(val, vm->detached_elem_class_id))) {
        if (ew != nullptr && ew->rc != nullptr && ew->rc->doc != nullptr) {
            if (out_doc != nullptr) *out_doc = ew->rc->doc;
            if (out_rc != nullptr) *out_rc = ew->rc;
            return ew->node;
        }
    }
    if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(val, vm->detached_doc_class_id))) {
        if (dw != nullptr && dw->rc != nullptr && dw->rc->doc != nullptr) {
            if (out_doc != nullptr) *out_doc = dw->rc->doc;
            if (out_rc != nullptr) *out_rc = dw->rc;
            return gravity_document_root(dw->rc->doc);
        }
    }
    if (!JS_IsUndefined(vm->host_doc_obj) &&
        JS_VALUE_GET_PTR(val) == JS_VALUE_GET_PTR(vm->host_doc_obj)) {
        GravityDocument* hdoc = get_host_doc(vm);
        if (hdoc != nullptr) {
            if (out_doc != nullptr) *out_doc = hdoc;
            if (out_rc != nullptr) out_rc->reset();
            return gravity_document_root(hdoc);
        }
    }
    return GRAVITY_NODE_INVALID;
}

GravityDocument* resolve_this_doc(QuickJsVmState* vm,
                                  JSValueConst this_val,
                                  std::shared_ptr<DetachedDocRc>* out_rc = nullptr) noexcept {
    if (vm == nullptr) return nullptr;
    if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(this_val, vm->detached_doc_class_id))) {
        if (dw != nullptr && dw->rc != nullptr) {
            if (out_rc != nullptr) *out_rc = dw->rc;
            return dw->rc->doc;
        }
    }
    if (out_rc != nullptr) out_rc->reset();
    return get_host_doc(vm);
}

JSValue make_doc_node_js(JSContext* ctx,
                         GravityDocument* doc,
                         const std::shared_ptr<DetachedDocRc>& rc,
                         GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* const host_doc = get_host_doc(vm);
    const bool is_host_doc = (doc == host_doc);
    if (node == gravity_document_root(doc) && vm != nullptr) {
        if (!rc || is_host_doc) {
            return !JS_IsUndefined(vm->host_doc_obj) ? JS_DupValue(ctx, vm->host_doc_obj) : JS_NULL;
        }
        for (const auto& ikv : vm->iframe_doc_wrappers) {
            if (auto* dw = static_cast<JsDetachedDocWrap*>(
                    JS_GetOpaque(ikv.second, vm->detached_doc_class_id))) {
                if (dw->rc != nullptr && dw->rc.get() == rc.get()) {
                    return JS_DupValue(ctx, ikv.second);
                }
            }
        }
        if (rc->cache_id != 0ULL) {
            if (auto dit = vm->detached_doc_wrappers.find(rc->cache_id);
                dit != vm->detached_doc_wrappers.end()) {
                return JS_DupValue(ctx, dit->second);
            }
        }
        JSValue dw_js = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
        if (!JS_IsException(dw_js)) {
            JS_SetOpaque(dw_js, new JsDetachedDocWrap{vm, rc, GRAVITY_NODE_INVALID});
            if (rc->cache_id != 0ULL) {
                vm->detached_doc_wrappers.emplace(rc->cache_id, JS_DupValue(ctx, dw_js));
            }
            return dw_js;
        }
    }
    if (!rc || is_host_doc) return make_element_js(ctx, node);
    if (vm == nullptr) return JS_NULL;
    if (rc->cache_id != 0ULL) {
        const DetachedNodeKey key{rc->cache_id, node};
        if (auto it = vm->detached_wrappers.find(key); it != vm->detached_wrappers.end()) {
            return JS_DupValue(ctx, it->second);
        }
        JSValue obj = JS_NewObjectClass(ctx, vm->detached_elem_class_id);
        if (JS_IsException(obj)) return obj;
        JS_SetOpaque(obj, new JsDetachedElemWrap{rc, node});
        assign_element_proto(ctx, vm, doc, node, obj);
        vm->detached_wrappers.emplace(key, JS_DupValue(ctx, obj));
        return obj;
    }
    JSValue obj = JS_NewObjectClass(ctx, vm->detached_elem_class_id);
    if (JS_IsException(obj)) return obj;
    JS_SetOpaque(obj, new JsDetachedElemWrap{rc, node});
    assign_element_proto(ctx, vm, doc, node, obj);
    return obj;
}

JSValue throw_dom_exception(JSContext* ctx, const char* name, const char* msg) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "DOMException");
    JSValue err = JS_UNDEFINED;
    if (JS_IsFunction(ctx, ctor)) {
        JSValueConst args[2] = {JS_NewString(ctx, msg), JS_NewString(ctx, name)};
        err = JS_CallConstructor(ctx, ctor, 2, const_cast<JSValue*>(args));
        JS_FreeValue(ctx, const_cast<JSValue&>(args[0]));
        JS_FreeValue(ctx, const_cast<JSValue&>(args[1]));
    }
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, global);
    if (JS_IsException(err) || JS_IsUndefined(err)) {
        JS_FreeValue(ctx, err);
        return JS_ThrowTypeError(ctx, "%s: %s", name, msg);
    }
    return JS_Throw(ctx, err);
}

bool is_attr_wrapper_js(JSContext* ctx, JSValueConst v) {
    if (!JS_IsObject(v)) return false;
    JSValue flag = JS_GetPropertyStr(ctx, v, "_isAttr");
    const bool r = JS_ToBool(ctx, flag) > 0;
    JS_FreeValue(ctx, flag);
    return r;
}

GravityNamespace parse_ns_uri_vm(QuickJsVmState* vm, JSContext* ctx, JSValueConst v, bool* out_wildcard = nullptr) {
    if (out_wildcard != nullptr) *out_wildcard = false;
    if (JS_IsNull(v) || JS_IsUndefined(v)) return GRAVITY_NS_NONE;
    const std::string s = js_to_std_string(ctx, v);
    if (s.empty()) return GRAVITY_NS_NONE;
    if (out_wildcard != nullptr && s == "*") { *out_wildcard = true; return GRAVITY_NS_NONE; }
    if (s == "http://www.w3.org/1999/xhtml") return GRAVITY_NS_HTML;
    if (s == "http://www.w3.org/2000/svg") return GRAVITY_NS_SVG;
    if (s == "http://www.w3.org/1998/Math/MathML") return GRAVITY_NS_MATHML;
    if (s == "http://www.w3.org/1999/xlink") return GRAVITY_NS_XLINK;
    if (s == "http://www.w3.org/XML/1998/namespace") return GRAVITY_NS_XML;
    if (s == "http://www.w3.org/2000/xmlns/") return GRAVITY_NS_XMLNS;
    if (vm != nullptr) {
        if (auto it = vm->custom_ns_ids.find(s); it != vm->custom_ns_ids.end()) {
            return it->second;
        }
        const uint32_t raw_id = vm->next_custom_ns_id++;
        const auto custom_ns = static_cast<GravityNamespace>(raw_id);
        vm->custom_ns_ids.emplace(s, custom_ns);
        vm->custom_ns_names.emplace(raw_id, s);
        return custom_ns;
    }
    return GRAVITY_NS_NONE;
}

GravityNamespace parse_ns_uri(JSContext* ctx, JSValueConst v, bool* out_wildcard = nullptr) {
    return parse_ns_uri_vm(vm_from_ctx(ctx), ctx, v, out_wildcard);
}

const char* ns_uri_cstr(GravityNamespace ns) noexcept {
    switch (ns) {
        case GRAVITY_NS_HTML: return "http://www.w3.org/1999/xhtml";
        case GRAVITY_NS_SVG: return "http://www.w3.org/2000/svg";
        case GRAVITY_NS_MATHML: return "http://www.w3.org/1998/Math/MathML";
        case GRAVITY_NS_XLINK: return "http://www.w3.org/1999/xlink";
        case GRAVITY_NS_XML: return "http://www.w3.org/XML/1998/namespace";
        case GRAVITY_NS_XMLNS: return "http://www.w3.org/2000/xmlns/";
        default: return nullptr;
    }
}

std::string ns_uri_vm(const QuickJsVmState* vm, GravityNamespace ns) {
    if (const char* u = ns_uri_cstr(ns); u != nullptr) return std::string(u);
    if (vm != nullptr) {
        if (auto it = vm->custom_ns_names.find(static_cast<uint32_t>(ns));
            it != vm->custom_ns_names.end()) {
            return it->second;
        }
    }
    return {};
}

JSValue collect_by_tag_js(JSContext* ctx,
                          GravityDocument* doc,
                          const std::shared_ptr<DetachedDocRc>& rc,
                          GravityNodeId root,
                          bool use_ns,
                          bool ns_wildcard,
                          GravityNamespace target_ns,
                          std::string_view qname) {
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return arr;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const bool name_wildcard = (qname == "*");
    std::string lower_qname(qname);
    for (char& ch : lower_qname) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    const bool doc_is_xml = is_detached_doc_xml(vm, doc);
    std::vector<GravityNodeId> stk;
    for (GravityNodeId ch = gravity_dom_node_last_child(doc, root);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_prev_sibling(doc, ch)) {
        stk.push_back(ch);
    }
    uint32_t out_i = 0U;
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityNamespace nns = gravity_dom_node_namespace(doc, nid);
            const GravityStrSpan sp = gravity_dom_node_tag_name(doc, nid);
            const std::string_view local_sv(sp.data != nullptr ? sp.data : "", sp.length);
            std::string qn_buf;
            std::string_view nm = local_sv;
            if (vm != nullptr) {
                if (auto pit = vm->elem_prefixes.find(doc_node_key(doc, nid));
                    pit != vm->elem_prefixes.end() && !pit->second.empty()) {
                    qn_buf = pit->second + ":" + std::string(local_sv);
                    nm = qn_buf;
                }
            }
            bool match = true;
            if (use_ns) {
                if (!ns_wildcard && nns != target_ns) match = false;
                if (match && !name_wildcard && local_sv != qname) match = false;
            } else {
                if (!name_wildcard) {
                    if (nns == GRAVITY_NS_HTML && !doc_is_xml) {
                        match = (nm == lower_qname);
                    } else {
                        match = (nm == qname);
                    }
                }
            }
            if (match) JS_SetPropertyUint32(ctx, arr, out_i++, make_doc_node_js(ctx, doc, rc, nid));
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    return arr;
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
    if (!vm->active_observers.empty()) {
        const std::vector<JsMutationObserverWrap*> obs_snap = vm->active_observers;
        std::vector<GravityDocument*> flushed;
        if (doc != nullptr) flushed.push_back(doc);
        for (JsMutationObserverWrap* mw : obs_snap) {
            if (mw == nullptr || mw->obs == nullptr) continue;
            GravityDocument* od = gravity_dom_mutation_observer_document(mw->obs);
            if (od != nullptr && std::find(flushed.begin(), flushed.end(), od) == flushed.end()) {
                flushed.push_back(od);
                gravity_dom_flush_mutation_observers(od);
            }
        }
    }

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
        poll_websockets_and_observers(vm);
    }
    poll_websockets_and_observers(vm);
}

std::string collect_node_text_rec(const GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return {};
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_TEXT) {
        const GravityStrSpan sp = gravity_dom_node_text(doc, node);
        return sp.data != nullptr ? std::string(sp.data, sp.length) : std::string{};
    }
    std::string out;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        out.append(collect_node_text_rec(doc, ch));
    }
    return out;
}

std::string collect_node_text(const GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return {};
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT) {
        const GravityStrSpan sp = gravity_dom_node_text(doc, node);
        return sp.data != nullptr ? std::string(sp.data, sp.length) : std::string{};
    }
    if (k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        GravityStrSpan tgt{}, dat{};
        if (gravity_dom_pi_info(doc, node, &tgt, &dat) && dat.data != nullptr) {
            return std::string(dat.data, dat.length);
        }
        return {};
    }
    return collect_node_text_rec(doc, node);
}

std::string collect_child_text_content(const GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return {};
    std::string out;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
            if (sp.data != nullptr && sp.length > 0U) out.append(sp.data, sp.length);
        }
    }
    return out;
}

std::string ascii_lower_str(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool elem_is_html_in_html_doc(const GravityDocument* doc, GravityNodeId node) noexcept {
    return doc != nullptr && node != GRAVITY_NODE_INVALID &&
           gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT &&
           gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML;
}

bool elem_get_attr_ci(const GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      GravityStrSpan* out) {
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const bool html_el = elem_is_html_in_html_doc(doc, node);
    const std::string target = html_el ? ascii_lower_str(name) : std::string(name);
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        std::string full_s(av.name_str.data ? av.name_str.data : "", av.name_str.length);
        if (av.prefix != GRAVITY_ATOM_INVALID && atoms != nullptr) {
            const GravityStrSpan psp = gravity_atom_name(atoms, av.prefix);
            if (psp.data != nullptr && psp.length > 0U) full_s = std::string(psp.data, psp.length) + ":" + full_s;
        }
        if (full_s == target) {
            if (out != nullptr) *out = av.value;
            return true;
        }
    }
    return false;
}

void elem_set_attr_ci(GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      std::string_view val) {
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const bool html_el = elem_is_html_in_html_doc(doc, node);
    const std::string target = html_el ? ascii_lower_str(name) : std::string(name);
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        std::string full_s(av.name_str.data ? av.name_str.data : "", av.name_str.length);
        if (av.prefix != GRAVITY_ATOM_INVALID) {
            const GravityStrSpan psp = gravity_atom_name(atoms, av.prefix);
            if (psp.data != nullptr && psp.length > 0U) full_s = std::string(psp.data, psp.length) + ":" + full_s;
        }
        if (full_s == target) {
            (void)gravity_dom_element_set_attr(doc, node, av.ns, av.prefix, av.name, val.data(), val.size());
            return;
        }
    }
    const GravityAtom a = html_el
                              ? gravity_atom_intern_ascii_lower(atoms, target.data(), target.size())
                              : gravity_atom_intern(atoms, target.data(), target.size());
    if (a != GRAVITY_ATOM_INVALID) {
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, a,
                                     val.data(), val.size());
    }
}

void elem_remove_attr_ci(GravityDocument* doc, GravityNodeId node, std::string_view name) {
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const bool html_el = elem_is_html_in_html_doc(doc, node);
    const std::string target = html_el ? ascii_lower_str(name) : std::string(name);
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        std::string full_s(av.name_str.data ? av.name_str.data : "", av.name_str.length);
        if (av.prefix != GRAVITY_ATOM_INVALID) {
            const GravityStrSpan psp = gravity_atom_name(atoms, av.prefix);
            if (psp.data != nullptr && psp.length > 0U) full_s = std::string(psp.data, psp.length) + ":" + full_s;
        }
        if (full_s == target) {
            gravity_dom_element_remove_attr_ns(doc, node, av.ns, av.name);
            return;
        }
    }
}

void on_dom_event_to_js(GravityDomEvent* ev, void* user_ctx) {
    auto* entry = static_cast<JsListenerEntry*>(user_ctx);
    if (entry == nullptr || entry->removed || entry->vm == nullptr || entry->vm->ctx == nullptr ||
        ev == nullptr || entry->vm->destroying) {
        return;
    }
    QuickJsVmState* vm = entry->vm;
    JSContext* ctx = vm->ctx;

    const uintptr_t ev_tag = static_cast<uintptr_t>(kDomNodeTypeAttribute);
    (void)ev_tag;
    const bool has_live_ev = !vm->active_dispatch_events.empty();
    JSValue ev_obj = has_live_ev ? JS_DupValue(ctx, vm->active_dispatch_events.back()) : JS_NewObject(ctx);
    if (JS_IsException(ev_obj)) return;
    if (!has_live_ev) {
        const bool is_pageshow =
            (ev->type != nullptr && ev->type_len == 8U && std::memcmp(ev->type, "pageshow", 8U) == 0);
        if (is_pageshow && !JS_IsUndefined(vm->pageshow_proto)) {
            (void)JS_SetPrototype(ctx, ev_obj, vm->pageshow_proto);
            JS_SetPropertyStr(ctx, ev_obj, "persisted", JS_NewBool(ctx, false));
        } else if (!JS_IsUndefined(vm->event_proto)) {
            (void)JS_SetPrototype(ctx, ev_obj, vm->event_proto);
        }
        JS_SetPropertyStr(ctx, ev_obj, "type",
                          JS_NewStringLen(ctx, ev->type != nullptr ? ev->type : "", ev->type_len));
        JS_SetPropertyStr(ctx, ev_obj, "isTrusted", JS_NewBool(ctx, true));
        JS_SetPropertyStr(ctx, ev_obj, "bubbles", JS_NewBool(ctx, ev->bubbles));
        JS_SetPropertyStr(ctx, ev_obj, "cancelable", JS_NewBool(ctx, ev->cancelable));
        JS_SetPropertyStr(ctx, ev_obj, "composed", JS_NewBool(ctx, ev->composed));
        JS_SetPropertyStr(ctx, ev_obj, "NONE", JS_NewInt32(ctx, 0));
        JS_SetPropertyStr(ctx, ev_obj, "CAPTURING_PHASE", JS_NewInt32(ctx, 1));
        JS_SetPropertyStr(ctx, ev_obj, "AT_TARGET", JS_NewInt32(ctx, 2));
        JS_SetPropertyStr(ctx, ev_obj, "BUBBLING_PHASE", JS_NewInt32(ctx, 3));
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
            JSValue cv = JS_GetPropertyStr(c, this_val, "cancelable");
            const bool can_cancel = JS_ToBool(c, cv) > 0;
            JS_FreeValue(c, cv);
            if (can_cancel) {
                JS_SetPropertyStr(c, this_val, "_prevented", JS_NewBool(c, true));
                JS_SetPropertyStr(c, this_val, "defaultPrevented", JS_NewBool(c, true));
            }
            return JS_UNDEFINED;
        };
        JS_SetPropertyStr(ctx, ev_obj, "stopPropagation",
                          JS_NewCFunction(ctx, stop_prop, "stopPropagation", 0));
        JS_SetPropertyStr(ctx, ev_obj, "stopImmediatePropagation",
                          JS_NewCFunction(ctx, stop_imm, "stopImmediatePropagation", 0));
        JS_SetPropertyStr(ctx, ev_obj, "preventDefault",
                          JS_NewCFunction(ctx, prevent_def, "preventDefault", 0));
        auto get_comp_path = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
            return JS_GetPropertyStr(c, this_val, "_composedPathArr");
        };
        JS_SetPropertyStr(ctx, ev_obj, "composedPath",
                          JS_NewCFunction(ctx, get_comp_path, "composedPath", 0));
    }
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId doc_root = (doc != nullptr) ? gravity_document_root(doc) : GRAVITY_NODE_INVALID;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue targ_js =
        (doc_root != GRAVITY_NODE_INVALID && ev->target == doc_root)
            ? JS_GetPropertyStr(ctx, global, "document")
            : make_element_js(ctx, ev->target);
    JSValue cur_js =
        (doc_root != GRAVITY_NODE_INVALID && ev->current_target == doc_root)
            ? JS_GetPropertyStr(ctx, global, "document")
            : make_element_js(ctx, ev->current_target);
    JS_SetPropertyStr(ctx, ev_obj, "target", JS_DupValue(ctx, targ_js));
    JS_SetPropertyStr(ctx, ev_obj, "srcElement", JS_DupValue(ctx, targ_js));
    JS_SetPropertyStr(ctx, ev_obj, "currentTarget", JS_DupValue(ctx, cur_js));
    JSValue rel_js = JS_NULL;
    if (ev->related_target != GRAVITY_NODE_INVALID) {
        rel_js = (doc_root != GRAVITY_NODE_INVALID && ev->related_target == doc_root)
                     ? JS_GetPropertyStr(ctx, global, "document")
                     : make_element_js(ctx, ev->related_target);
    }
    JS_SetPropertyStr(ctx, ev_obj, "relatedTarget", rel_js);
    JS_SetPropertyStr(ctx, ev_obj, "eventPhase", JS_NewInt32(ctx, static_cast<int32_t>(ev->phase)));
    JS_SetPropertyStr(ctx, ev_obj, "defaultPrevented", JS_NewBool(ctx, ev->default_prevented));
    JSValue cp_arr = JS_NewArray(ctx);
    uint32_t cpi = 0U;
    if (ev->composed_path != nullptr && ev->composed_path_len > 0U) {
        for (size_t i = 0U; i < ev->composed_path_len; ++i) {
            JSValue cp_node = (doc_root != GRAVITY_NODE_INVALID && ev->composed_path[i] == doc_root)
                                  ? JS_GetPropertyStr(ctx, global, "document")
                                  : make_element_js(ctx, ev->composed_path[i]);
            JS_SetPropertyUint32(ctx, cp_arr, cpi++, cp_node);
        }
    }
    if (doc_root != GRAVITY_NODE_INVALID &&
        (ev->composed_path == nullptr || ev->composed_path_len == 0U ||
         ev->composed_path[ev->composed_path_len - 1U] == doc_root)) {
        JS_SetPropertyUint32(ctx, cp_arr, cpi++, JS_DupValue(ctx, global));
    }
    JS_SetPropertyStr(ctx, ev_obj, "_composedPathArr", cp_arr);
    JS_SetPropertyStr(ctx, ev_obj, "_stopped", JS_NewBool(ctx, ev->propagation_stopped));
    JS_SetPropertyStr(ctx, ev_obj, "_stopped_imm", JS_NewBool(ctx, ev->stop_immediate_propagation));
    JS_SetPropertyStr(ctx, ev_obj, "_prevented", JS_NewBool(ctx, ev->default_prevented));
    JS_FreeValue(ctx, targ_js);
    JS_FreeValue(ctx, global);

    JSValue fn_dup = JS_DupValue(ctx, entry->fn);
    if (entry->once) entry->removed = true;

    const bool target_in_shadow =
        (doc != nullptr && ev->current_target != GRAVITY_NODE_INVALID &&
         gravity_dom_node_kind(doc, gravity_dom_tree_root(doc, ev->current_target)) == GRAVITY_NODE_SHADOW_ROOT);
    JSValue g_ev_hold = JS_GetGlobalObject(ctx);
    JSValue realm_fn = JS_GetPropertyStr(ctx, g_ev_hold, "_gravityGetRealm");
    JSValue realm_obj = JS_UNDEFINED;
    if (JS_IsFunction(ctx, realm_fn)) {
        JSValue r_arg = fn_dup;
        realm_obj = JS_Call(ctx, realm_fn, g_ev_hold, 1, &r_arg);
    }
    JS_FreeValue(ctx, realm_fn);
    if (!JS_IsObject(realm_obj)) {
        JS_FreeValue(ctx, realm_obj);
        realm_obj = JS_DupValue(ctx, g_ev_hold);
    }
    JSValue prev_cur_ev = JS_GetPropertyStr(ctx, realm_obj, "_gravityCurEv");
    JS_SetPropertyStr(ctx, realm_obj, "_gravityCurEv",
                      target_in_shadow ? JS_UNDEFINED : JS_DupValue(ctx, ev_obj));
    if (entry->passive) JS_SetPropertyStr(ctx, ev_obj, "_inPassive", JS_TRUE);

    JSValueConst argv[1] = {ev_obj};
    JSValue ret = JS_UNDEFINED;
    if (JS_IsFunction(ctx, fn_dup)) {
        ret = JS_Call(ctx, fn_dup, cur_js, 1, argv);
    } else if (JS_IsObject(fn_dup)) {
        JSValue chk_fn = JS_GetPropertyStr(ctx, g_ev_hold, "_gravityIsRevokedProxy");
        bool is_revoked = false;
        if (JS_IsFunction(ctx, chk_fn)) {
            JSValue r_arg = fn_dup;
            JSValue rv = JS_Call(ctx, chk_fn, g_ev_hold, 1, &r_arg);
            is_revoked = JS_ToBool(ctx, rv) > 0;
            JS_FreeValue(ctx, rv);
        }
        JS_FreeValue(ctx, chk_fn);
        if (is_revoked) {
            JSValue err_v = JS_ThrowTypeError(ctx, "Cannot perform 'get' on a proxy that has been revoked");
            JS_FreeValue(ctx, err_v);
            report_uncaught_js_exception(vm, fn_dup);
        } else {
            JSValue he = JS_GetPropertyStr(ctx, fn_dup, "handleEvent");
            bool he_revoked = false;
            if (!JS_IsException(he) && JS_IsObject(he)) {
                JSValue chk2 = JS_GetPropertyStr(ctx, g_ev_hold, "_gravityIsRevokedProxy");
                if (JS_IsFunction(ctx, chk2)) {
                    JSValue h_arg = he;
                    JSValue rv = JS_Call(ctx, chk2, g_ev_hold, 1, &h_arg);
                    he_revoked = JS_ToBool(ctx, rv) > 0;
                    JS_FreeValue(ctx, rv);
                }
                JS_FreeValue(ctx, chk2);
            }
            if (JS_IsException(he)) {
                report_uncaught_js_exception(vm, fn_dup);
            } else if (!he_revoked && JS_IsFunction(ctx, he)) {
                ret = JS_Call(ctx, he, fn_dup, 1, argv);
            } else {
                JSValue err_v = JS_ThrowTypeError(ctx, "EventListener.handleEvent is not a function");
                JS_FreeValue(ctx, err_v);
                report_uncaught_js_exception(vm, fn_dup);
            }
            JS_FreeValue(ctx, he);
        }
    }
    if (JS_IsException(ret)) report_uncaught_js_exception(vm, fn_dup);
    if (entry->passive) JS_SetPropertyStr(ctx, ev_obj, "_inPassive", JS_FALSE);
    JS_SetPropertyStr(ctx, realm_obj, "_gravityCurEv", prev_cur_ev);
    JS_FreeValue(ctx, realm_obj);
    JS_FreeValue(ctx, g_ev_hold);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, fn_dup);
    JS_FreeValue(ctx, cur_js);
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
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &val)) {
        return JS_NewString(ctx, "");
    }
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

void bind_global_id_if_needed(JSContext* ctx, std::string_view id) {
    if (id.empty()) return;
    JSValue glob = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, glob, "_gravityBindId");
    if (JS_IsFunction(ctx, fn)) {
        JSValue arg = JS_NewStringLen(ctx, id.data(), id.size());
        JSValue r = JS_Call(ctx, fn, glob, 1, &arg);
        JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, glob);
}

JSValue js_elem_set_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_ID, s.data(), s.size());
        bind_global_id_if_needed(ctx, s);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_class_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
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
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        GravityStrSpan cur{};
        const bool had = gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &cur);
        const std::string_view cur_sv(had && cur.data != nullptr ? cur.data : "", had ? cur.length : 0U);
        if (!had || cur_sv != s) {
            bool had_tr = false;
            if (gravity_dom_node_parent(doc, node) != GRAVITY_NODE_INVALID) {
                JSValue global = JS_GetGlobalObject(ctx);
                JSValue snap_fn = JS_GetPropertyStr(ctx, global, "_gravityPreClassSnap");
                if (JS_IsFunction(ctx, snap_fn)) {
                    JSValue arg = this_val;
                    JSValue res = JS_Call(ctx, snap_fn, JS_UNDEFINED, 1, &arg);
                    had_tr = JS_ToBool(ctx, res) > 0;
                    JS_FreeValue(ctx, res);
                }
                JS_FreeValue(ctx, snap_fn);
                JS_FreeValue(ctx, global);
            }
            gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                         GRAVITY_ATOM_ATTR_CLASS, s.data(), s.size());
            if (had_tr) {
                JSValue global = JS_GetGlobalObject(ctx);
                JSValue post_fn = JS_GetPropertyStr(ctx, global, "_gravityPostClassSnap");
                if (JS_IsFunction(ctx, post_fn)) {
                    JSValue arg = this_val;
                    JSValue res = JS_Call(ctx, post_fn, JS_UNDEFINED, 1, &arg);
                    JS_FreeValue(ctx, res);
                }
                JS_FreeValue(ctx, post_fn);
                JS_FreeValue(ctx, global);
            }
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_value(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    if (gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TEXTAREA) {
        const std::string t = collect_child_text_content(doc, node);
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
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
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
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan sp{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, "checked", &sp));
}

JSValue js_elem_set_checked(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (JS_ToBool(ctx, argv[0]) > 0) elem_set_attr_ci(doc, node, "checked", "checked");
        else elem_remove_attr_ci(doc, node, "checked");
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_disabled(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan sp{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, "disabled", &sp));
}

JSValue js_elem_set_disabled(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (JS_ToBool(ctx, argv[0]) > 0) elem_set_attr_ci(doc, node, "disabled", "disabled");
        else elem_remove_attr_ci(doc, node, "disabled");
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_text_content(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_DOCUMENT ||
        gravity_dom_node_kind(doc, node) == GRAVITY_NODE_DOCUMENT_TYPE) {
        return JS_NULL;
    }
    const std::string t = collect_node_text(doc, node);
    return JS_NewStringLen(ctx, t.data(), t.size());
}

JSValue js_elem_set_text_content(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const GravityNodeKind k = gravity_dom_node_kind(doc, node);
        if (k == GRAVITY_NODE_DOCUMENT || k == GRAVITY_NODE_DOCUMENT_TYPE) return JS_UNDEFINED;
        const std::string s = (JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) ? std::string{} : js_to_std_string(ctx, argv[0]);
        gravity_dom_set_text_content(doc, node, s.data(), s.size());
        if (!rc) maybe_run_inline_script(vm, doc, node);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_inner_html(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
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
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string html = js_to_std_string(ctx, argv[0]);
        gravity_html_set_inner_html(doc, node, html.data(), html.size(), nullptr);
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
        if (vm != nullptr) {
            const uint64_t drid = doc_realm_id(vm, doc);
            std::vector<GravityNodeId> pstk;
            for (GravityNodeId c = gravity_dom_node_first_child(doc, node);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                pstk.push_back(c);
            }
            while (!pstk.empty()) {
                const GravityNodeId cn = pstk.back();
                pstk.pop_back();
                vm->node_creation_realm_id[doc_node_key(doc, cn)] = drid;
                if (is_node_connected_doc(doc, cn) && gravity_dom_node_kind(doc, cn) == GRAVITY_NODE_ELEMENT) {
                    upgrade_node_if_custom(vm, doc, cn);
                    (void)invoke_custom_reaction_ex(vm, doc, cn, "connectedCallback", 0, nullptr);
                }
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    pstk.push_back(ch);
                }
            }
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_outer_html(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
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

JSValue js_elem_set_outer_html(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeId parent = gravity_dom_node_parent(doc, node);
    if (parent == GRAVITY_NODE_INVALID) {
        return throw_dom_exception(ctx, "NoModificationAllowedError", "Element has no parent");
    }
    const std::string html = js_to_std_string(ctx, argv[0]);
    GravityNodeId tmp = GRAVITY_NODE_INVALID;
    GravityHtmlParseOptions opts = gravity_html_default_options();
    if (gravity_html_parse_fragment_utf8(
            doc, parent, html.data(), html.size(), &opts, &tmp) == GRAVITY_OK &&
        tmp != GRAVITY_NODE_INVALID) {
        std::vector<GravityNodeId> inserted;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, tmp); ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            inserted.push_back(ch);
        }
        (void)gravity_dom_replace_child(doc, parent, tmp, node);
        gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
        if (!rc && is_node_connected_doc(doc, parent)) {
            for (const GravityNodeId ch : inserted) notify_subtree_connection(vm, doc, ch, true);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_tag_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k != GRAVITY_NODE_ELEMENT) return JS_UNDEFINED;
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    std::string nm(sp.data != nullptr ? sp.data : "", sp.length);
    if (vm != nullptr) {
        if (auto pit = vm->elem_prefixes.find(doc_node_key(doc, node)); pit != vm->elem_prefixes.end() && !pit->second.empty()) {
            nm = pit->second + ":" + nm;
        }
    }
    if (gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML && !is_detached_doc_xml(vm, doc)) {
        for (char& c : nm) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return JS_NewStringLen(ctx, nm.data(), nm.size());
}

JSValue js_elem_get_node_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT) {
        return JS_NewString(ctx, is_cdata_node(vm, doc, node) ? "#cdata-section" : "#text");
    }
    if (k == GRAVITY_NODE_COMMENT) return JS_NewString(ctx, "#comment");
    if (k == GRAVITY_NODE_DOCUMENT) return JS_NewString(ctx, "#document");
    if (k == GRAVITY_NODE_DOCUMENT_FRAGMENT || k == GRAVITY_NODE_SHADOW_ROOT) {
        return JS_NewString(ctx, "#document-fragment");
    }
    if (k == GRAVITY_NODE_DOCUMENT_TYPE) {
        GravityDoctypeView dtv{};
        if (gravity_dom_doctype_info(doc, node, &dtv)) {
            return JS_NewStringLen(
                ctx, dtv.name.data != nullptr ? dtv.name.data : "", dtv.name.length);
        }
        return JS_NewString(ctx, "");
    }
    if (k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        GravityStrSpan tgt{}, dat{};
        if (gravity_dom_pi_info(doc, node, &tgt, &dat) && tgt.data != nullptr) {
            return JS_NewStringLen(ctx, tgt.data, tgt.length);
        }
        return JS_NewString(ctx, "");
    }
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    std::string nm(sp.data != nullptr ? sp.data : "", sp.length);
    if (vm != nullptr) {
        if (auto pit = vm->elem_prefixes.find(doc_node_key(doc, node)); pit != vm->elem_prefixes.end() && !pit->second.empty()) {
            nm = pit->second + ":" + nm;
        }
    }
    if (gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML && !is_detached_doc_xml(vm, doc)) {
        for (char& c : nm) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return JS_NewStringLen(ctx, nm.data(), nm.size());
}

JSValue js_elem_get_local_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return JS_NULL;
    }
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    return JS_NewStringLen(ctx, sp.data != nullptr ? sp.data : "", sp.length);
}

JSValue js_elem_get_namespace_uri(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return JS_NULL;
    }
    const GravityNamespace ns = gravity_dom_node_namespace(doc, node);
    const std::string u = ns_uri_vm(vm, ns);
    if (!u.empty()) return JS_NewStringLen(ctx, u.data(), u.size());
    if (vm != nullptr) {
        if (auto nit = vm->elem_custom_ns_uri.find(doc_node_key(doc, node));
            nit != vm->elem_custom_ns_uri.end() && !nit->second.empty()) {
            return JS_NewStringLen(ctx, nit->second.data(), nit->second.size());
        }
    }
    return JS_NULL;
}

JSValue js_elem_get_node_type(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewInt32(ctx, kDomNodeTypeElement);
    switch (gravity_dom_node_kind(doc, node)) {
        case GRAVITY_NODE_TEXT:
            return JS_NewInt32(ctx, is_cdata_node(vm, doc, node) ? kDomNodeTypeCdataSection : kDomNodeTypeText);
        case GRAVITY_NODE_COMMENT: return JS_NewInt32(ctx, kDomNodeTypeComment);
        case GRAVITY_NODE_DOCUMENT: return JS_NewInt32(ctx, kDomNodeTypeDocument);
        case GRAVITY_NODE_DOCUMENT_TYPE: return JS_NewInt32(ctx, kDomNodeTypeDocumentType);
        case GRAVITY_NODE_PROCESSING_INSTRUCTION: return JS_NewInt32(ctx, kDomNodeTypeProcessingInstruction);
        case GRAVITY_NODE_DOCUMENT_FRAGMENT:
        case GRAVITY_NODE_SHADOW_ROOT: return JS_NewInt32(ctx, kDomNodeTypeFragment);
        default: return JS_NewInt32(ctx, kDomNodeTypeElement);
    }
}

JSValue js_elem_get_parent(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_doc_node_js(ctx, doc, rc, gravity_dom_node_parent(doc, node));
}

JSValue js_elem_get_parent_element(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNodeId p = gravity_dom_node_parent(doc, node);
    if (p == GRAVITY_NODE_INVALID || gravity_dom_node_kind(doc, p) != GRAVITY_NODE_ELEMENT) {
        return JS_NULL;
    }
    return make_doc_node_js(ctx, doc, rc, p);
}

JSValue js_elem_get_first_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_doc_node_js(ctx, doc, rc, gravity_dom_node_first_child(doc, node));
}

JSValue js_elem_get_first_elem_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) return make_doc_node_js(ctx, doc, rc, ch);
    }
    return JS_NULL;
}

JSValue js_elem_get_last_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_doc_node_js(ctx, doc, rc, gravity_dom_node_last_child(doc, node));
}

JSValue js_elem_get_next_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_doc_node_js(ctx, doc, rc, gravity_dom_node_next_sibling(doc, node));
}

JSValue js_elem_get_next_elem_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId s = gravity_dom_node_next_sibling(doc, node); s != GRAVITY_NODE_INVALID;
         s = gravity_dom_node_next_sibling(doc, s)) {
        if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT) return make_doc_node_js(ctx, doc, rc, s);
    }
    return JS_NULL;
}

JSValue js_elem_get_prev_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_doc_node_js(ctx, doc, rc, gravity_dom_node_prev_sibling(doc, node));
}

JSValue js_elem_get_prev_elem_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, node); s != GRAVITY_NODE_INVALID;
         s = gravity_dom_node_prev_sibling(doc, s)) {
        if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT) return make_doc_node_js(ctx, doc, rc, s);
    }
    return JS_NULL;
}

JSValue js_elem_get_last_elem_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId ch = gravity_dom_node_last_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_prev_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) return make_doc_node_js(ctx, doc, rc, ch);
    }
    return JS_NULL;
}

JSValue js_elem_get_child_elem_count(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewUint32(ctx, 0U);
    uint32_t cnt = 0U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) ++cnt;
    }
    return JS_NewUint32(ctx, cnt);
}

JSValue make_child_array(JSContext* ctx,
                         GravityDocument* doc,
                         const std::shared_ptr<DetachedDocRc>& rc,
                         GravityNodeId parent,
                         bool elements_only) {
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID) return arr;
    uint32_t idx = 0U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, parent); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (!elements_only || gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) {
            JS_SetPropertyUint32(ctx, arr, idx++, make_doc_node_js(ctx, doc, rc, ch));
        }
    }
    return arr;
}

JSValue js_elem_get_children(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    return make_child_array(ctx, doc, rc, node, true);
}

JSValue js_elem_get_child_nodes(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    return make_child_array(ctx, doc, rc, node, false);
}

JSValue js_elem_get_title(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityStrSpan val{};
    if (!elem_get_attr_ci(doc, node, "title", &val) || val.data == nullptr) {
        return JS_NewString(ctx, "");
    }
    return JS_NewStringLen(ctx, val.data, val.length);
}

JSValue js_elem_set_title(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        elem_set_attr_ci(doc, node, "title", s);
    }
    return JS_UNDEFINED;
}

JSValue js_table_get_rows(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return arr;
    uint32_t idx = 0U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) != GRAVITY_NODE_ELEMENT) continue;
        const GravityAtom a = gravity_dom_node_local_name(doc, ch);
        if (a == GRAVITY_ATOM_TR) {
            JS_SetPropertyUint32(ctx, arr, idx++, make_doc_node_js(ctx, doc, rc, ch));
        } else if (a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT) {
            for (GravityNodeId r = gravity_dom_node_first_child(doc, ch); r != GRAVITY_NODE_INVALID;
                 r = gravity_dom_node_next_sibling(doc, r)) {
                if (gravity_dom_node_kind(doc, r) == GRAVITY_NODE_ELEMENT &&
                    gravity_dom_node_local_name(doc, r) == GRAVITY_ATOM_TR) {
                    JS_SetPropertyUint32(ctx, arr, idx++, make_doc_node_js(ctx, doc, rc, r));
                }
            }
        }
    }
    return arr;
}

JSValue js_table_get_cells(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return arr;
    uint32_t idx = 0U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) != GRAVITY_NODE_ELEMENT) continue;
        const GravityAtom a = gravity_dom_node_local_name(doc, ch);
        if (a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH) {
            JS_SetPropertyUint32(ctx, arr, idx++, make_doc_node_js(ctx, doc, rc, ch));
        }
    }
    return arr;
}

JSValue js_table_get_tbodies(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return arr;
    uint32_t idx = 0U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_local_name(doc, ch) == GRAVITY_ATOM_TBODY) {
            JS_SetPropertyUint32(ctx, arr, idx++, make_doc_node_js(ctx, doc, rc, ch));
        }
    }
    return arr;
}

JSValue js_table_section_find(JSContext* ctx, JSValueConst this_val, GravityAtom wanted) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_local_name(doc, ch) == wanted) {
            return make_doc_node_js(ctx, doc, rc, ch);
        }
    }
    return JS_NULL;
}

JSValue js_table_get_caption(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    return js_table_section_find(ctx, tv, GRAVITY_ATOM_CAPTION);
}
JSValue js_table_get_thead(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    return js_table_section_find(ctx, tv, GRAVITY_ATOM_THEAD);
}
JSValue js_table_get_tfoot(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    return js_table_section_find(ctx, tv, GRAVITY_ATOM_TFOOT);
}

static GravityNodeId find_form_owner_for_elem(const GravityDocument* doc,
                                           GravityNodeId node,
                                           bool allow_custom) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT ||
        gravity_dom_node_namespace(doc, node) != GRAVITY_NS_HTML) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityAtom ln = gravity_dom_node_local_name(doc, node);
    bool is_ctrl =
        (ln == GRAVITY_ATOM_BUTTON || ln == GRAVITY_ATOM_INPUT || ln == GRAVITY_ATOM_SELECT ||
         ln == GRAVITY_ATOM_TEXTAREA || ln == GRAVITY_ATOM_FIELDSET || ln == GRAVITY_ATOM_OBJECT ||
         ln == GRAVITY_ATOM_OUTPUT);
    if (!is_ctrl && allow_custom) {
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, node);
        if (tsp.data != nullptr &&
            std::string_view(tsp.data, tsp.length).find('-') != std::string_view::npos) {
            is_ctrl = true;
        }
    }
    if (!is_ctrl) return GRAVITY_NODE_INVALID;
    GravityStrSpan fid{};
    if (elem_get_attr_ci(doc, node, "form", &fid)) {
        if (fid.data == nullptr || fid.length == 0U) return GRAVITY_NODE_INVALID;
        const GravityNodeId tree_root = gravity_dom_tree_root(doc, node);
        const std::string_view wanted_id(fid.data, fid.length);
        if (gravity_dom_node_kind(doc, tree_root) == GRAVITY_NODE_DOCUMENT ||
            gravity_dom_node_kind(doc, tree_root) == GRAVITY_NODE_SHADOW_ROOT) {
            std::vector<GravityNodeId> stk{tree_root};
            while (!stk.empty()) {
                const GravityNodeId cand = stk.back();
                stk.pop_back();
                if (gravity_dom_node_kind(doc, cand) == GRAVITY_NODE_ELEMENT) {
                    GravityStrSpan cid{};
                    if (gravity_dom_element_get_attr(doc, cand, GRAVITY_ATOM_ATTR_ID, &cid) &&
                        cid.data != nullptr &&
                        std::string_view(cid.data, cid.length) == wanted_id) {
                        if (gravity_dom_node_namespace(doc, cand) == GRAVITY_NS_HTML &&
                            gravity_dom_node_local_name(doc, cand) == GRAVITY_ATOM_FORM) {
                            return cand;
                        }
                        return GRAVITY_NODE_INVALID;
                    }
                }
                std::vector<GravityNodeId> kids;
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, cand);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    kids.push_back(ch);
                }
                for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
            }
        }
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId f = gravity_dom_form_owner(doc, node);
    if (f != GRAVITY_NODE_INVALID) return f;
    for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
         anc != GRAVITY_NODE_INVALID;
         anc = gravity_dom_node_parent(doc, anc)) {
        if (gravity_dom_node_kind(doc, anc) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, anc) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(doc, anc) == GRAVITY_ATOM_FORM) {
            return anc;
        }
    }
    return GRAVITY_NODE_INVALID;
}

JSValue js_elem_get_form(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNodeId f = find_form_owner_for_elem(doc, node, false);
    return (f != GRAVITY_NODE_INVALID) ? make_doc_node_js(ctx, doc, rc, f) : JS_NULL;
}

std::string find_attr_ns_str(const QuickJsVmState* vm,
                             const GravityDocument* doc,
                             GravityNodeId node,
                             const GravityAttrView& av) {
    const std::string u = ns_uri_vm(vm, av.ns);
    if (!u.empty()) return u;
    if (vm != nullptr && doc != nullptr && node != GRAVITY_NODE_INVALID && av.ns == GRAVITY_NS_NONE) {
        if (auto it = vm->attr_custom_ns.find(doc_node_key(doc, node)); it != vm->attr_custom_ns.end()) {
            for (const auto& pr : it->second) {
                if (pr.first == av.name) return pr.second;
            }
        }
    }
    return {};
}

JSValue make_attr_js(JSContext* ctx,
                     JSValueConst owner_elem,
                     const GravityAtomTable* atoms,
                     const GravityAttrView& av) {
    std::string pfx_s;
    if (av.prefix != GRAVITY_ATOM_INVALID && atoms != nullptr) {
        const GravityStrSpan psp = gravity_atom_name(atoms, av.prefix);
        if (psp.data != nullptr && psp.length > 0U) pfx_s.assign(psp.data, psp.length);
    }
    const std::string local_s(av.name_str.data != nullptr ? av.name_str.data : "", av.name_str.length);
    const std::string full_s = pfx_s.empty() ? local_s : (pfx_s + ":" + local_s);
    const std::string val_s(av.value.data != nullptr ? av.value.data : "", av.value.length);
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue attr_ctor = JS_GetPropertyStr(ctx, global, "Attr");
    JSValue aobj = JS_UNDEFINED;
    if (JS_IsFunction(ctx, attr_ctor)) {
        JSValueConst cargs[2] = {
            JS_NewStringLen(ctx, full_s.data(), full_s.size()),
            JS_NewStringLen(ctx, val_s.data(), val_s.size())};
        aobj = JS_CallConstructor(ctx, attr_ctor, 2, const_cast<JSValue*>(cargs));
        JS_FreeValue(ctx, const_cast<JSValue&>(cargs[0]));
        JS_FreeValue(ctx, const_cast<JSValue&>(cargs[1]));
    } else {
        aobj = JS_NewObject(ctx);
    }
    JS_FreeValue(ctx, attr_ctor);
    JS_FreeValue(ctx, global);
    JS_SetPropertyStr(ctx, aobj, "name", JS_NewStringLen(ctx, full_s.data(), full_s.size()));
    JS_SetPropertyStr(ctx, aobj, "localName", JS_NewStringLen(ctx, local_s.data(), local_s.size()));
    JS_SetPropertyStr(ctx, aobj, "prefix",
                      pfx_s.empty() ? JS_NULL : JS_NewStringLen(ctx, pfx_s.data(), pfx_s.size()));
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* edoc = nullptr;
    const GravityNodeId enode = resolve_doc_node(vm, owner_elem, &edoc);
    const std::string ns_s = find_attr_ns_str(vm, edoc, enode, av);
    JS_SetPropertyStr(ctx, aobj, "namespaceURI",
                      !ns_s.empty() ? JS_NewStringLen(ctx, ns_s.data(), ns_s.size()) : JS_NULL);
    JS_SetPropertyStr(ctx, aobj, "_v", JS_NewStringLen(ctx, val_s.data(), val_s.size()));
    JS_SetPropertyStr(ctx, aobj, "ownerElement", JS_DupValue(ctx, owner_elem));
    return aobj;
}

JSValue js_elem_get_prefix(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (vm != nullptr && doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (auto pit = vm->elem_prefixes.find(doc_node_key(doc, node));
            pit != vm->elem_prefixes.end() && !pit->second.empty()) {
            return JS_NewStringLen(ctx, pit->second.data(), pit->second.size());
        }
    }
    return JS_NULL;
}

JSValue js_elem_get_attributes(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return arr;
    }
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), make_attr_js(ctx, this_val, atoms, av));
    }
    return arr;
}

std::u16string js_to_u16string(JSContext* ctx, JSValueConst val) {
    size_t len = 0U;
    const uint16_t* p = JS_ToCStringLenUTF16(ctx, &len, val);
    if (p == nullptr) return {};
    std::u16string out(reinterpret_cast<const char16_t*>(p), len);
    JS_FreeCStringUTF16(ctx, p);
    return out;
}

bool has_lone_surrogate_u16(const std::u16string& s) noexcept {
    for (size_t i = 0U; i < s.size(); ++i) {
        const uint16_t c = static_cast<uint16_t>(s[i]);
        if (c >= 0xD800U && c <= 0xDBFFU) {
            if (i + 1U < s.size()) {
                const uint16_t c2 = static_cast<uint16_t>(s[i + 1U]);
                if (c2 >= 0xDC00U && c2 <= 0xDFFFU) { ++i; continue; }
            }
            return true;
        }
        if (c >= 0xDC00U && c <= 0xDFFFU) return true;
    }
    return false;
}

std::u16string utf8_to_u16_lossy(std::string_view s) {
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0U;
    while (i < s.size()) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        uint32_t cp = 0U;
        if (b0 < 0x80U) { cp = b0; ++i; }
        else if ((b0 & 0xE0U) == 0xC0U && i + 1U < s.size()) {
            cp = ((b0 & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i + 1U]) & 0x3FU); i += 2U;
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < s.size()) {
            cp = ((b0 & 0x0FU) << 12U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 2U]) & 0x3FU); i += 3U;
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < s.size()) {
            cp = ((b0 & 0x07U) << 18U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 12U) |
                 ((static_cast<uint8_t>(s[i + 2U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 3U]) & 0x3FU); i += 4U;
        } else { cp = 0xFFFDU; ++i; }
        if (cp <= 0xFFFFU) out.push_back(static_cast<char16_t>(cp));
        else {
            cp -= 0x10000U;
            out.push_back(static_cast<char16_t>(0xD800U + (cp >> 10U)));
            out.push_back(static_cast<char16_t>(0xDC00U + (cp & 0x3FFU)));
        }
    }
    return out;
}

std::string u16_to_utf8_lossy(const std::u16string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0U; i < s.size(); ++i) {
        uint32_t cp = static_cast<uint16_t>(s[i]);
        if (cp >= 0xD800U && cp <= 0xDBFFU && i + 1U < s.size()) {
            const uint32_t lo = static_cast<uint16_t>(s[i + 1U]);
            if (lo >= 0xDC00U && lo <= 0xDFFFU) {
                cp = 0x10000U + (((cp - 0xD800U) << 10U) | (lo - 0xDC00U));
                ++i;
            } else cp = 0xFFFDU;
        } else if (cp >= 0xD800U && cp <= 0xDFFFU) {
            cp = 0xFFFDU;
        }
        if (cp < 0x80U) out.push_back(static_cast<char>(cp));
        else if (cp < 0x800U) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp < 0x10000U) {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }
    return out;
}

std::u16string read_cdata_u16(const QuickJsVmState* vm, const GravityDocument* doc, GravityNodeId node) {
    if (vm != nullptr) {
        if (auto it = vm->cdata_utf16.find(doc_node_key(doc, node)); it != vm->cdata_utf16.end()) {
            return it->second;
        }
    }
    return utf8_to_u16_lossy(collect_node_text(doc, node));
}

void sync_cdata_u16_cache(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId node, const std::u16string& u16) {
    if (vm == nullptr) return;
    const DetachedNodeKey k = doc_node_key(doc, node);
    if (has_lone_surrogate_u16(u16)) vm->cdata_utf16[k] = u16;
    else vm->cdata_utf16.erase(k);
}

JSValue js_elem_get_data(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT || k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        if (vm != nullptr) {
            if (auto it = vm->cdata_utf16.find(doc_node_key(doc, node)); it != vm->cdata_utf16.end()) {
                return JS_NewStringUTF16(ctx, reinterpret_cast<const uint16_t*>(it->second.data()),
                                         it->second.size());
            }
        }
        const std::string t = collect_node_text(doc, node);
        return JS_NewStringLen(ctx, t.data(), t.size());
    }
    return JS_NULL;
}

JSValue js_elem_set_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const GravityNodeKind k = gravity_dom_node_kind(doc, node);
        if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT || k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            const std::u16string u16 = JS_IsNull(argv[0]) ? std::u16string{} : js_to_u16string(ctx, argv[0]);
            const std::string utf8 = u16_to_utf8_lossy(u16);
            gravity_dom_set_text(doc, node, utf8.data(), utf8.size());
            sync_cdata_u16_cache(vm, doc, node, u16);
            gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_LAYOUT | GRAVITY_DIRTY_PAINT);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_char_length(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT || k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        if (vm != nullptr) {
            if (auto it = vm->cdata_utf16.find(doc_node_key(doc, node)); it != vm->cdata_utf16.end()) {
                return JS_NewUint32(ctx, static_cast<uint32_t>(it->second.size()));
            }
        }
        const std::string t = collect_node_text(doc, node);
        return JS_NewUint32(ctx, static_cast<uint32_t>(utf8_to_utf16_len(t)));
    }
    return JS_UNDEFINED;
}

JSValue js_char_substring_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "substringData requires 2 args");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    uint32_t off = 0U, cnt = 0U;
    (void)JS_ToUint32(ctx, &off, argv[0]);
    (void)JS_ToUint32(ctx, &cnt, argv[1]);
    const std::u16string cur = read_cdata_u16(vm, doc, node);
    if (off > cur.size()) {
        return throw_dom_exception(ctx, "IndexSizeError", "substringData offset out of range");
    }
    const std::u16string sub = cur.substr(off, cnt);
    return JS_NewStringUTF16(ctx, reinterpret_cast<const uint16_t*>(sub.data()), sub.size());
}

JSValue js_char_append_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "appendData requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        std::u16string cur = read_cdata_u16(vm, doc, node);
        const std::u16string add = js_to_u16string(ctx, argv[0]);
        const bool need_u16 = (vm != nullptr && vm->cdata_utf16.count(doc_node_key(doc, node)) > 0U) ||
                              has_lone_surrogate_u16(add);
        if (!need_u16) {
            const std::string s = u16_to_utf8_lossy(add);
            (void)gravity_dom_character_data_append(doc, node, s.data(), s.size());
        } else {
            cur.append(add);
            const std::string utf8 = u16_to_utf8_lossy(cur);
            (void)gravity_dom_set_text(doc, node, utf8.data(), utf8.size());
            sync_cdata_u16_cache(vm, doc, node, cur);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_char_insert_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "insertData requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        uint32_t off = 0U;
        (void)JS_ToUint32(ctx, &off, argv[0]);
        std::u16string cur = read_cdata_u16(vm, doc, node);
        if (off > cur.size()) {
            return throw_dom_exception(ctx, "IndexSizeError", "insertData offset out of range");
        }
        const std::u16string add = js_to_u16string(ctx, argv[1]);
        const std::string utf8_raw = collect_node_text(doc, node);
        if (!has_lone_surrogate_u16(cur) && !has_lone_surrogate_u16(add) &&
            !(off > 0U && off < cur.size() && cur[off] >= 0xDC00U && cur[off] <= 0xDFFFU)) {
            const size_t b_off = utf16_to_utf8_offset(utf8_raw, off, nullptr);
            const std::string s = u16_to_utf8_lossy(add);
            if (gravity_dom_character_data_insert(doc, node, b_off, s.data(), s.size()) != GRAVITY_OK) {
                return throw_dom_exception(ctx, "IndexSizeError", "insertData offset out of range");
            }
        } else {
            cur.insert(off, add);
            const std::string utf8 = u16_to_utf8_lossy(cur);
            (void)gravity_dom_set_text(doc, node, utf8.data(), utf8.size());
            sync_cdata_u16_cache(vm, doc, node, cur);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_char_delete_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "deleteData requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        uint32_t off = 0U, cnt = 0U;
        (void)JS_ToUint32(ctx, &off, argv[0]);
        (void)JS_ToUint32(ctx, &cnt, argv[1]);
        std::u16string cur = read_cdata_u16(vm, doc, node);
        if (off > cur.size()) {
            return throw_dom_exception(ctx, "IndexSizeError", "deleteData offset out of range");
        }
        const bool cuts_pair = (off < cur.size() && cur[off] >= 0xDC00U && cur[off] <= 0xDFFFU) ||
                               (off + cnt < cur.size() && cur[off + cnt] >= 0xDC00U && cur[off + cnt] <= 0xDFFFU);
        if (!has_lone_surrogate_u16(cur) && !cuts_pair) {
            const std::string utf8_raw = collect_node_text(doc, node);
            const size_t b_start = utf16_to_utf8_offset(utf8_raw, off, nullptr);
            const size_t b_end = utf16_to_utf8_offset(utf8_raw, static_cast<size_t>(off) + cnt, nullptr);
            const size_t b_cnt = (b_end > b_start) ? (b_end - b_start) : 0U;
            if (gravity_dom_character_data_delete(doc, node, b_start, b_cnt) != GRAVITY_OK) {
                return throw_dom_exception(ctx, "IndexSizeError", "deleteData offset out of range");
            }
        } else {
            cur.erase(off, cnt);
            const std::string utf8 = u16_to_utf8_lossy(cur);
            (void)gravity_dom_set_text(doc, node, utf8.data(), utf8.size());
            sync_cdata_u16_cache(vm, doc, node, cur);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_char_replace_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "replaceData requires 3 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        uint32_t off = 0U, cnt = 0U;
        (void)JS_ToUint32(ctx, &off, argv[0]);
        (void)JS_ToUint32(ctx, &cnt, argv[1]);
        std::u16string cur = read_cdata_u16(vm, doc, node);
        if (off > cur.size()) {
            return throw_dom_exception(ctx, "IndexSizeError", "replaceData offset out of range");
        }
        const std::u16string rep = js_to_u16string(ctx, argv[2]);
        const bool cuts_pair = (off < cur.size() && cur[off] >= 0xDC00U && cur[off] <= 0xDFFFU) ||
                               (off + cnt < cur.size() && cur[off + cnt] >= 0xDC00U && cur[off + cnt] <= 0xDFFFU);
        if (!has_lone_surrogate_u16(cur) && !has_lone_surrogate_u16(rep) && !cuts_pair) {
            const std::string utf8_raw = collect_node_text(doc, node);
            const size_t b_start = utf16_to_utf8_offset(utf8_raw, off, nullptr);
            const size_t b_end = utf16_to_utf8_offset(utf8_raw, static_cast<size_t>(off) + cnt, nullptr);
            const size_t b_cnt = (b_end > b_start) ? (b_end - b_start) : 0U;
            const std::string s = u16_to_utf8_lossy(rep);
            if (gravity_dom_character_data_replace(doc, node, b_start, b_cnt, s.data(), s.size()) != GRAVITY_OK) {
                return throw_dom_exception(ctx, "IndexSizeError", "replaceData offset out of range");
            }
        } else {
            cur.replace(off, cnt, rep);
            const std::string utf8 = u16_to_utf8_lossy(cur);
            (void)gravity_dom_set_text(doc, node, utf8.data(), utf8.size());
            sync_cdata_u16_cache(vm, doc, node, cur);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_text_split_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "splitText requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_TEXT) {
        return JS_NULL;
    }
    uint32_t off = 0U;
    (void)JS_ToUint32(ctx, &off, argv[0]);
    const std::u16string cur = read_cdata_u16(vm, doc, node);
    if (off > cur.size()) {
        return throw_dom_exception(ctx, "IndexSizeError", "splitText offset out of range");
    }
    const std::u16string head_u16 = cur.substr(0U, off);
    const std::u16string tail_u16 = cur.substr(off);
    const std::string tail_u8 = u16_to_utf8_lossy(tail_u16);
    const GravityNodeId fresh = gravity_dom_create_text(doc, tail_u8.data(), tail_u8.size());
    if (fresh == GRAVITY_NODE_INVALID) return JS_NULL;
    if (is_cdata_node(vm, doc, node)) vm->cdata_nodes.insert(doc_node_key(doc, fresh));
    sync_cdata_u16_cache(vm, doc, fresh, tail_u16);
    const GravityNodeId parent = gravity_dom_node_parent(doc, node);
    if (parent != GRAVITY_NODE_INVALID) {
        const GravityNodeId nxt = gravity_dom_node_next_sibling(doc, node);
        (void)gravity_dom_insert_before(doc, parent, fresh, nxt);
    }
    const std::string head_u8 = u16_to_utf8_lossy(head_u16);
    (void)gravity_dom_set_text(doc, node, head_u8.data(), head_u8.size());
    sync_cdata_u16_cache(vm, doc, node, head_u16);
    return make_doc_node_js(ctx, doc, rc, fresh);
}

JSValue js_text_whole_text(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_TEXT) {
        return JS_UNDEFINED;
    }
    GravityNodeId first = node;
    while (true) {
        const GravityNodeId p = gravity_dom_node_prev_sibling(doc, first);
        if (p == GRAVITY_NODE_INVALID || gravity_dom_node_kind(doc, p) != GRAVITY_NODE_TEXT) break;
        first = p;
    }
    std::string out;
    for (GravityNodeId cur = first;
         cur != GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_TEXT;
         cur = gravity_dom_node_next_sibling(doc, cur)) {
        const GravityStrSpan sp = gravity_dom_node_text(doc, cur);
        if (sp.data != nullptr && sp.length > 0U) out.append(sp.data, sp.length);
    }
    return JS_NewStringLen(ctx, out.data(), out.size());
}

JSValue js_doctype_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    GravityDoctypeView dtv{};
    if (doc == nullptr || node == GRAVITY_NODE_INVALID || !gravity_dom_doctype_info(doc, node, &dtv)) {
        return JS_UNDEFINED;
    }
    return JS_NewStringLen(ctx, dtv.name.data != nullptr ? dtv.name.data : "", dtv.name.length);
}

JSValue js_doctype_public_id(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    GravityDoctypeView dtv{};
    if (doc == nullptr || node == GRAVITY_NODE_INVALID || !gravity_dom_doctype_info(doc, node, &dtv)) {
        return JS_UNDEFINED;
    }
    return JS_NewStringLen(
        ctx, dtv.public_id.data != nullptr ? dtv.public_id.data : "", dtv.public_id.length);
}

JSValue js_doctype_system_id(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    GravityDoctypeView dtv{};
    if (doc == nullptr || node == GRAVITY_NODE_INVALID || !gravity_dom_doctype_info(doc, node, &dtv)) {
        return JS_UNDEFINED;
    }
    return JS_NewStringLen(
        ctx, dtv.system_id.data != nullptr ? dtv.system_id.data : "", dtv.system_id.length);
}

JSValue js_elem_get_href(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    GravityStrSpan val{};
    if (!elem_get_attr_ci(doc, node, "href", &val) || val.data == nullptr) {
        return JS_NewString(ctx, "");
    }
    GravityUrl* base_u = nullptr;
    if (vm != nullptr && vm->host.get_page_url != nullptr) {
        const GravityStrSpan pu = vm->host.get_page_url(vm->host.host_ctx);
        if (pu.data != nullptr && pu.length > 0U) {
            (void)gravity_url_parse(pu.data, pu.length, nullptr, nullptr, &base_u);
        }
    }
    GravityUrl* resolved = nullptr;
    JSValue res = JS_UNDEFINED;
    if (gravity_url_parse(val.data, val.length, base_u, nullptr, &resolved) == GRAVITY_OK && resolved != nullptr) {
        const GravityStrSpan hsp = gravity_url_href(resolved);
        res = JS_NewStringLen(ctx, hsp.data != nullptr ? hsp.data : "", hsp.length);
        gravity_url_destroy(resolved);
    } else {
        res = JS_NewStringLen(ctx, val.data, val.length);
    }
    gravity_url_destroy(base_u);
    return res;
}

JSValue js_elem_set_href(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        elem_set_attr_ci(doc, node, "href", s);
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

JSValue js_pi_get_target(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    GravityStrSpan tgt{}, dat{};
    if (gravity_dom_pi_info(doc, node, &tgt, &dat)) {
        return JS_NewStringLen(ctx, tgt.data != nullptr ? tgt.data : "", tgt.length);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_content_document(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    GravityDocument* owner_doc = nullptr;
    std::shared_ptr<DetachedDocRc> owner_rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &owner_doc, &owner_rc);
    if (owner_doc == nullptr || node == GRAVITY_NODE_INVALID ||
        !is_node_connected_doc(owner_doc, node) ||
        vm->pending_iframe_post_connect.contains(node)) {
        return JS_NULL;
    }
    if (owner_rc != nullptr) {
        if (!owner_rc->has_browsing_context) return JS_NULL;
        const DetachedNodeKey nkey = doc_node_key(owner_doc, node);
        auto nit = vm->nested_iframe_docs.find(nkey);
        std::shared_ptr<DetachedDocRc> sub_rc;
        if (nit != vm->nested_iframe_docs.end() && nit->second != nullptr && nit->second->doc != nullptr) {
            sub_rc = nit->second;
        } else {
            static constexpr std::string_view kNestedBlankHtml = "<!DOCTYPE html><body></body>";
            GravityDocument* blank_doc = nullptr;
            GravityHtmlParseOptions hopts = gravity_html_default_options();
            hopts.allocator = vm->adapter != nullptr ? vm->adapter->allocator : nullptr;
            hopts.scripting_enabled = false;
            if (gravity_html_parse_utf8(kNestedBlankHtml.data(),
                                        kNestedBlankHtml.size(), &hopts, &blank_doc) != GRAVITY_OK ||
                blank_doc == nullptr) {
                return JS_NULL;
            }
            sub_rc = std::make_shared<DetachedDocRc>();
            sub_rc->doc = blank_doc;
            sub_rc->owns = true;
            sub_rc->has_browsing_context = true;
            sub_rc->content_type = "text/html";
            sub_rc->cache_id = ++vm->next_doc_cache_id;
            vm->nested_iframe_docs.emplace(nkey, sub_rc);
        }
        if (auto dit = vm->detached_doc_wrappers.find(sub_rc->cache_id);
            dit != vm->detached_doc_wrappers.end()) {
            return JS_DupValue(ctx, dit->second);
        }
        JSValue d = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
        if (JS_IsException(d)) return d;
        JS_SetOpaque(d, new JsDetachedDocWrap{vm, sub_rc, node});
        vm->detached_doc_wrappers.emplace(sub_rc->cache_id, JS_DupValue(ctx, d));
        return d;
    }
    if (vm->host.get_iframe_document == nullptr) return JS_NULL;
    GravityDocument* sub_doc = vm->host.get_iframe_document(node, vm->host.host_ctx);
    if (sub_doc == nullptr) return JS_NULL;
    std::string ct = "text/html";
    if (vm->host.iframe_content_type != nullptr) {
        const GravityStrSpan ct_sp = vm->host.iframe_content_type(node, vm->host.host_ctx);
        if (ct_sp.data != nullptr && ct_sp.length > 0U) ct.assign(ct_sp.data, ct_sp.length);
    }
    const bool is_xml = (ct == "application/xml" || ct == "text/xml" ||
                         ct == "application/xhtml+xml" || ct == "image/svg+xml" ||
                         ct.ends_with("+xml"));
    if (is_xml) vm->xml_docs.insert(sub_doc);
    if (auto wit = vm->iframe_doc_wrappers.find(node); wit != vm->iframe_doc_wrappers.end()) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(wit->second, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr) {
                if (dw->rc->doc != sub_doc) {
                    dw->rc->doc = sub_doc;
                    dw->rc->cache_id = ++vm->next_doc_cache_id;
                }
                dw->rc->is_xml = is_xml;
                dw->rc->content_type = ct;
            }
        }
        return JS_DupValue(ctx, wit->second);
    }
    auto rc = std::make_shared<DetachedDocRc>();
    rc->doc = sub_doc;
    rc->owns = false;
    rc->has_browsing_context = true;
    rc->is_xml = is_xml;
    rc->content_type = std::move(ct);
    rc->cache_id = ++vm->next_doc_cache_id;
    JSValue d = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
    if (JS_IsException(d)) return d;
    if (is_xml) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue xc = JS_GetPropertyStr(ctx, g, "XMLDocument");
        JSValue xp = JS_GetPropertyStr(ctx, xc, "prototype");
        if (JS_IsObject(xp)) (void)JS_SetPrototype(ctx, d, xp);
        JS_FreeValue(ctx, xp);
        JS_FreeValue(ctx, xc);
        JS_FreeValue(ctx, g);
    }
    JS_SetOpaque(d, new JsDetachedDocWrap{vm, std::move(rc), node});
    vm->iframe_doc_wrappers.emplace(node, JS_DupValue(ctx, d));
    return d;
}

JSValue js_elem_get_content(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeId frag = gravity_dom_template_content(doc, node);
    return frag != GRAVITY_NODE_INVALID ? make_doc_node_js(ctx, doc, rc, frag) : JS_UNDEFINED;
}

JSValue js_elem_get_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string name = js_to_std_string(ctx, argv[0]);
    GravityStrSpan val{};
    if (!elem_get_attr_ci(doc, node, name, &val)) return JS_NULL;
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

JSValue js_elem_set_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string aname = js_to_std_string(ctx, argv[0]);
        auto valid_attr_name = [](std::string_view nm) {
            if (nm.empty()) return false;
            for (const unsigned char ch : nm) {
                if (ch == '\0' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
                    ch == '\f' || ch == '/' || ch == '>' || ch == '=') {
                    return false;
                }
            }
            return true;
        };
        if (!valid_attr_name(aname)) {
            return throw_dom_exception(ctx, "InvalidCharacterError", "Invalid attribute name");
        }
        const std::string nval = js_to_std_string(ctx, argv[1]);
        GravityStrSpan old_sp{};
        const bool had_old = elem_get_attr_ci(doc, node, aname, &old_sp);
        const std::string old_s =
            had_old && old_sp.data != nullptr ? std::string(old_sp.data, old_sp.length) : std::string{};
        elem_set_attr_ci(doc, node, aname, nval);
        if (!rc) maybe_notify_custom_attr_change(vm, doc, node, aname, had_old, old_s, true, nval);
        if (!rc && (aname == "id" || aname == "ID")) bind_global_id_if_needed(ctx, nval);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_remove_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string aname = js_to_std_string(ctx, argv[0]);
        GravityStrSpan old_sp{};
        const bool had_old = elem_get_attr_ci(doc, node, aname, &old_sp);
        const std::string old_s =
            had_old && old_sp.data != nullptr ? std::string(old_sp.data, old_sp.length) : std::string{};
        elem_remove_attr_ci(doc, node, aname);
        if (had_old && !rc) {
            maybe_notify_custom_attr_change(vm, doc, node, aname, true, old_s, false, {});
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_has_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan val{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, js_to_std_string(ctx, argv[0]), &val));
}

JSValue js_elem_has_attributes(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return JS_FALSE;
    }
    return JS_NewBool(ctx, gravity_dom_element_attr_count(doc, node) > 0U);
}

JSValue js_elem_toggle_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "toggleAttribute requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    const std::string name = js_to_std_string(ctx, argv[0]);
    if (name.empty()) {
        return throw_dom_exception(ctx, "InvalidCharacterError", "Empty attribute name");
    }
    for (const unsigned char ch : name) {
        if (ch == '\0' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' ||
            ch == '\f' || ch == '/' || ch == '>' || ch == '=') {
            return throw_dom_exception(ctx, "InvalidCharacterError", "Invalid attribute name");
        }
    }
    GravityStrSpan val{};
    const bool has = elem_get_attr_ci(doc, node, name, &val);
    const bool has_force = (argc >= 2 && !JS_IsUndefined(argv[1]));
    const bool force_val = has_force ? (JS_ToBool(ctx, argv[1]) > 0) : !has;
    if (force_val) {
        if (!has) elem_set_attr_ci(doc, node, name, "");
        return JS_TRUE;
    }
    if (has) elem_remove_attr_ci(doc, node, name);
    return JS_FALSE;
}

JSValue js_elem_get_attribute_names(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return arr;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        std::string nm(av.name_str.data ? av.name_str.data : "", av.name_str.length);
        if (av.prefix != GRAVITY_ATOM_INVALID && atoms != nullptr) {
            const GravityStrSpan psp = gravity_atom_name(atoms, av.prefix);
            if (psp.data && psp.length > 0U) nm = std::string(psp.data, psp.length) + ":" + nm;
        }
        JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), JS_NewStringLen(ctx, nm.data(), nm.size()));
    }
    return arr;
}

bool find_attr_view_ns(const GravityDocument* doc,
                       GravityNodeId node,
                       GravityNamespace ns,
                       std::string_view local_name,
                       GravityAttrView* out_av) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID || out_av == nullptr) return false;
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        if (av.ns != ns) continue;
        const std::string_view anm(av.name_str.data ? av.name_str.data : "", av.name_str.length);
        if (anm == local_name) {
            *out_av = av;
            return true;
        }
    }
    return false;
}

JSValue js_elem_get_attribute_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "getAttributeNS requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNamespace ns = parse_ns_uri(ctx, argv[0]);
    const std::string local = js_to_std_string(ctx, argv[1]);
    GravityAttrView av{};
    if (!find_attr_view_ns(doc, node, ns, local, &av)) return JS_NULL;
    return JS_NewStringLen(ctx, av.value.data ? av.value.data : "", av.value.length);
}

JSValue js_elem_has_attribute_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "hasAttributeNS requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityAttrView av{};
    return JS_NewBool(ctx, find_attr_view_ns(doc, node, parse_ns_uri(ctx, argv[0]),
                                             js_to_std_string(ctx, argv[1]), &av));
}

bool validate_qname_and_ns(JSContext* ctx,
                           std::string_view ns_str,
                           std::string_view qname,
                           std::string* out_pfx,
                           std::string* out_local,
                           JSValue* out_err,
                           bool is_attr = false);

JSValue js_elem_set_attribute_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "setAttributeNS requires 3 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNamespace ns = parse_ns_uri_vm(vm, ctx, argv[0]);
    const std::string ns_str = (JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) ? std::string{} : js_to_std_string(ctx, argv[0]);
    const std::string qname = js_to_std_string(ctx, argv[1]);
    const std::string val = js_to_std_string(ctx, argv[2]);
    std::string pfx;
    std::string local;
    JSValue qerr = JS_UNDEFINED;
    if (!validate_qname_and_ns(ctx, ns_str, qname, &pfx, &local, &qerr, true)) {
        return qerr;
    }
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    GravityAttrView old_av{};
    GravityAtom pfx_a = pfx.empty() ? GRAVITY_ATOM_INVALID : gravity_atom_intern(atoms, pfx.data(), pfx.size());
    if (find_attr_view_ns(doc, node, ns, local, &old_av)) {
        pfx_a = old_av.prefix;
    }
    const GravityAtom nm_a = gravity_atom_intern(atoms, local.data(), local.size());
    (void)gravity_dom_element_set_attr(doc, node, ns, pfx_a, nm_a, val.data(), val.size());
    if (vm != nullptr) {
        auto& vec = vm->attr_custom_ns[doc_node_key(doc, node)];
        vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const auto& p) { return p.first == nm_a; }), vec.end());
        if (ns == GRAVITY_NS_NONE && !ns_str.empty()) vec.emplace_back(nm_a, ns_str);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_remove_attribute_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "removeAttributeNS requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNamespace ns = parse_ns_uri(ctx, argv[0]);
    const std::string local = js_to_std_string(ctx, argv[1]);
    GravityAttrView av{};
    if (find_attr_view_ns(doc, node, ns, local, &av)) {
        (void)gravity_dom_element_remove_attr_ns(doc, node, av.ns, av.name);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_attribute_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "getAttributeNode requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string target = js_to_std_string(ctx, argv[0]);
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < cnt; ++i) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, i, &av)) continue;
        std::string full_s(av.name_str.data ? av.name_str.data : "", av.name_str.length);
        if (av.prefix != GRAVITY_ATOM_INVALID && atoms != nullptr) {
            const GravityStrSpan psp = gravity_atom_name(atoms, av.prefix);
            if (psp.data && psp.length > 0U) full_s = std::string(psp.data, psp.length) + ":" + full_s;
        }
        bool match = (full_s == target);
        if (!match && gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML && !is_detached_doc_xml(vm, doc)) {
            match = gravity_str_eq_ascii_ci({full_s.data(), full_s.size()}, {target.data(), target.size()});
        }
        if (match) return make_attr_js(ctx, this_val, atoms, av);
    }
    return JS_NULL;
}

JSValue js_elem_get_attribute_node_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "getAttributeNodeNS requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    GravityAttrView av{};
    if (!find_attr_view_ns(doc, node, parse_ns_uri(ctx, argv[0]), js_to_std_string(ctx, argv[1]), &av)) {
        return JS_NULL;
    }
    return make_attr_js(ctx, this_val, gravity_document_atoms_const(doc), av);
}

JSValue js_elem_set_attribute_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || !is_attr_wrapper_js(ctx, argv[0])) {
        return JS_ThrowTypeError(ctx, "setAttributeNode requires Attr node");
    }
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    JSValue nmv = JS_GetPropertyStr(ctx, argv[0], "localName");
    JSValue pfxv = JS_GetPropertyStr(ctx, argv[0], "prefix");
    JSValue nsv = JS_GetPropertyStr(ctx, argv[0], "namespaceURI");
    JSValue valv = JS_GetPropertyStr(ctx, argv[0], "value");
    const std::string local = js_to_std_string(ctx, nmv);
    const std::string pfx = (JS_IsNull(pfxv) || JS_IsUndefined(pfxv)) ? std::string{} : js_to_std_string(ctx, pfxv);
    const GravityNamespace ns = parse_ns_uri(ctx, nsv);
    const std::string val = js_to_std_string(ctx, valv);
    JS_FreeValue(ctx, nmv); JS_FreeValue(ctx, pfxv); JS_FreeValue(ctx, nsv); JS_FreeValue(ctx, valv);
    GravityAttrView old_av{};
    JSValue old_js = find_attr_view_ns(doc, node, ns, local, &old_av)
                         ? make_attr_js(ctx, this_val, gravity_document_atoms_const(doc), old_av)
                         : JS_NULL;
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom pfx_a = pfx.empty() ? GRAVITY_ATOM_INVALID : gravity_atom_intern(atoms, pfx.data(), pfx.size());
    const GravityAtom nm_a = gravity_atom_intern(atoms, local.data(), local.size());
    (void)gravity_dom_element_set_attr(doc, node, ns, pfx_a, nm_a, val.data(), val.size());
    JS_SetPropertyStr(ctx, argv[0], "ownerElement", JS_DupValue(ctx, this_val));
    return old_js;
}

JSValue js_elem_remove_attribute_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || !is_attr_wrapper_js(ctx, argv[0])) {
        return JS_ThrowTypeError(ctx, "removeAttributeNode requires Attr node");
    }
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    JSValue owner_v = JS_GetPropertyStr(ctx, argv[0], "ownerElement");
    const bool same_owner = JS_IsObject(owner_v) && (JS_VALUE_GET_PTR(owner_v) == JS_VALUE_GET_PTR(this_val));
    JS_FreeValue(ctx, owner_v);
    if (!same_owner) {
        return throw_dom_exception(ctx, "NotFoundError", "Attr is not an attribute of this element");
    }
    JSValue lnv = JS_GetPropertyStr(ctx, argv[0], "localName");
    JSValue nsv = JS_GetPropertyStr(ctx, argv[0], "namespaceURI");
    const std::string local = js_to_std_string(ctx, lnv);
    const GravityNamespace ns = parse_ns_uri_vm(vm, ctx, nsv);
    JS_FreeValue(ctx, lnv); JS_FreeValue(ctx, nsv);
    GravityAttrView av{};
    if (!find_attr_view_ns(doc, node, ns, local, &av)) {
        return throw_dom_exception(ctx, "NotFoundError", "Attr not found on element");
    }
    (void)gravity_dom_element_remove_attr_ns(doc, node, av.ns, av.name);
    JS_SetPropertyStr(ctx, argv[0], "ownerElement", JS_NULL);
    return JS_DupValue(ctx, argv[0]);
}

bool adopt_node_across_docs(QuickJsVmState* vm,
                            JSContext* ctx,
                            JSValueConst node_js,
                            GravityDocument* src_doc,
                            const std::shared_ptr<DetachedDocRc>& src_rc,
                            GravityNodeId src_node,
                            GravityDocument* dst_doc,
                            const std::shared_ptr<DetachedDocRc>& dst_rc,
                            GravityNodeId* out_node) {
    if (out_node == nullptr || src_doc == nullptr || dst_doc == nullptr ||
        src_node == GRAVITY_NODE_INVALID) {
        return false;
    }
    if (src_doc == dst_doc) {
        *out_node = src_node;
        return true;
    }
    (void)gravity_dom_remove_child(src_doc, src_node);
    std::vector<std::pair<GravityNodeId, GravityNodeId>> id_map;
    const GravityNodeId moved = clone_subtree_into(vm, src_doc, src_node, dst_doc, true, &id_map);
    if (moved == GRAVITY_NODE_INVALID) return false;
    GravityDocument* const host_doc = get_host_doc(vm);
    const bool dst_is_host = (dst_doc == host_doc);
    const uint64_t src_cid = (src_doc == host_doc) ? 0ULL : (src_rc ? src_rc->cache_id : 0ULL);
    const uint64_t dst_cid = dst_is_host ? 0ULL : (dst_rc ? dst_rc->cache_id : 0ULL);
    std::shared_ptr<DetachedDocRc> target_rc = dst_rc;
    if (!target_rc && !dst_is_host) {
        target_rc = std::make_shared<DetachedDocRc>();
        target_rc->doc = dst_doc;
        target_rc->owns = false;
        target_rc->is_xml = is_detached_doc_xml(vm, dst_doc);
        target_rc->cache_id = dst_cid;
    }

    auto transfer_wrapper = [&](JSValue w_dup, GravityNodeId new_n) {
        if (auto* ew = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(w_dup, vm->detached_elem_class_id))) {
            if (dst_is_host) {
                auto host_rc = std::make_shared<DetachedDocRc>();
                host_rc->doc = dst_doc;
                host_rc->owns = false;
                host_rc->is_xml = false;
                host_rc->cache_id = 0ULL;
                ew->rc = std::move(host_rc);
            } else {
                ew->rc = target_rc;
            }
            ew->node = new_n;
            vm->detached_wrappers.emplace(DetachedNodeKey{dst_cid, new_n}, JS_DupValue(ctx, w_dup));
        } else if (JS_GetOpaque(w_dup, vm->element_class_id) != nullptr) {
            const void* ptr = JS_VALUE_GET_PTR(w_dup);
            if (dst_is_host) {
                vm->adopted_host_elems.erase(ptr);
                JS_SetOpaque(w_dup, encode_node_opaque(new_n));
                vm->custom_wrappers[new_n] = JS_DupValue(ctx, w_dup);
            } else {
                vm->adopted_host_elems[ptr] = {target_rc, new_n};
                if (dst_cid != 0ULL) {
                    vm->detached_wrappers.emplace(DetachedNodeKey{dst_cid, new_n}, JS_DupValue(ctx, w_dup));
                }
            }
        }
        JS_FreeValue(ctx, w_dup);
    };

    const uint64_t fallback_src_rid = doc_realm_id(vm, src_doc);
    for (const auto& kv : id_map) {
        const GravityNodeId old_n = kv.first;
        const GravityNodeId new_n = kv.second;
        const DetachedNodeKey ok = doc_node_key(src_doc, old_n);
        const DetachedNodeKey nk = doc_node_key(dst_doc, new_n);
        auto r_it = vm->node_creation_realm_id.find(ok);
        vm->node_creation_realm_id[nk] =
            (r_it != vm->node_creation_realm_id.end()) ? r_it->second : fallback_src_rid;
        JSValue found = JS_UNDEFINED;
        if (auto dit = vm->detached_wrappers.find(DetachedNodeKey{src_cid, old_n});
            dit != vm->detached_wrappers.end()) {
            found = dit->second;
            vm->detached_wrappers.erase(dit);
        } else if (src_doc == host_doc) {
            if (auto cit = vm->custom_wrappers.find(old_n); cit != vm->custom_wrappers.end()) {
                found = cit->second;
                vm->custom_wrappers.erase(cit);
            }
        }
        if (!JS_IsUndefined(found)) {
            transfer_wrapper(found, new_n);
        } else if (old_n == src_node && !JS_IsUndefined(node_js)) {
            transfer_wrapper(JS_DupValue(ctx, node_js), new_n);
        }
    }
    *out_node = moved;
    return true;
}

JSValue js_elem_append_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "appendChild requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* cdoc = nullptr;
    std::shared_ptr<DetachedDocRc> rc, crc;
    const GravityNodeId parent = resolve_doc_node(vm, this_val, &doc, &rc);
    if (is_attr_wrapper_js(ctx, argv[0])) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Attr nodes cannot be inserted");
    }
    GravityNodeId child = resolve_doc_node(vm, argv[0], &cdoc, &crc);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID || cdoc == nullptr || child == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "appendChild: argument is not a Node");
    }
    if (doc != cdoc && !adopt_node_across_docs(vm, ctx, argv[0], cdoc, crc, child, doc, rc, &child)) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
    }
    const bool has_bc = (!rc || rc->has_browsing_context);
    const bool was_conn = has_bc && is_node_connected_doc(doc, child);
    std::vector<GravityNodeId> post_roots;
    if (has_bc && is_node_connected_doc(doc, parent) && !was_conn) {
        if (gravity_dom_node_kind(doc, child) == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            for (GravityNodeId fc = gravity_dom_node_first_child(doc, child);
                 fc != GRAVITY_NODE_INVALID;
                 fc = gravity_dom_node_next_sibling(doc, fc)) {
                post_roots.push_back(fc);
            }
        } else {
            post_roots.push_back(child);
        }
    }
    if (gravity_dom_append_child(doc, parent, child) != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (has_bc) {
        maybe_run_inline_script(vm, doc, parent);
        run_post_insertion_steps(vm, doc, post_roots, true);
    }
    return JS_DupValue(ctx, argv[0]);
}

JSValue js_elem_remove_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "removeChild requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* cdoc = nullptr;
    std::shared_ptr<DetachedDocRc> rc, crc;
    const GravityNodeId parent = resolve_doc_node(vm, this_val, &doc, &rc);
    const GravityNodeId child = resolve_doc_node(vm, argv[0], &cdoc, &crc);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID || cdoc == nullptr || child == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "removeChild: argument is not a Node");
    }
    if (doc != cdoc || gravity_dom_node_parent(doc, child) != parent) {
        return throw_dom_exception(ctx, "NotFoundError", "The node to be removed is not a child of this node");
    }
    const bool was_conn = !rc && is_node_connected_doc(doc, child);
    if (gravity_dom_remove_child(doc, child) == GRAVITY_OK) {
        if (was_conn) notify_subtree_connection(vm, doc, child, false);
        return JS_DupValue(ctx, argv[0]);
    }
    return throw_dom_exception(ctx, "NotFoundError", "Failed to remove child");
}

JSValue js_elem_insert_before(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "insertBefore requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* cdoc = nullptr;
    std::shared_ptr<DetachedDocRc> rc, crc;
    const GravityNodeId parent = resolve_doc_node(vm, this_val, &doc, &rc);
    if (is_attr_wrapper_js(ctx, argv[0])) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Attr nodes cannot be inserted");
    }
    GravityNodeId child = resolve_doc_node(vm, argv[0], &cdoc, &crc);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID || cdoc == nullptr || child == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "insertBefore: node argument is not a Node");
    }
    GravityNodeId ref = GRAVITY_NODE_INVALID;
    GravityDocument* rdoc = nullptr;
    if (!JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        if (is_attr_wrapper_js(ctx, argv[1])) {
            return throw_dom_exception(ctx, "NotFoundError", "Reference Attr is not a child");
        }
        ref = resolve_doc_node(vm, argv[1], &rdoc);
        if (rdoc == nullptr || ref == GRAVITY_NODE_INVALID) {
            return JS_ThrowTypeError(ctx, "insertBefore: reference child is not a Node");
        }
    }
    const GravityNodeKind pk = gravity_dom_node_kind(doc, parent);
    if (pk != GRAVITY_NODE_DOCUMENT && pk != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        pk != GRAVITY_NODE_SHADOW_ROOT && pk != GRAVITY_NODE_ELEMENT) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Parent cannot contain children");
    }
    if (doc == cdoc && (child == parent || gravity_dom_contains(doc, child, parent))) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Ancestor cannot be inserted into descendant");
    }
    if (ref != GRAVITY_NODE_INVALID && (rdoc != doc || gravity_dom_node_parent(doc, ref) != parent)) {
        return throw_dom_exception(ctx, "NotFoundError", "Reference node is not a child");
    }
    if (doc != cdoc && !adopt_node_across_docs(vm, ctx, argv[0], cdoc, crc, child, doc, rc, &child)) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
    }
    const bool has_bc = (!rc || rc->has_browsing_context);
    const bool was_conn = has_bc && is_node_connected_doc(doc, child);
    std::vector<GravityNodeId> post_roots;
    if (has_bc && is_node_connected_doc(doc, parent) && !was_conn) {
        if (gravity_dom_node_kind(doc, child) == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            for (GravityNodeId fc = gravity_dom_node_first_child(doc, child);
                 fc != GRAVITY_NODE_INVALID;
                 fc = gravity_dom_node_next_sibling(doc, fc)) {
                post_roots.push_back(fc);
            }
        } else {
            post_roots.push_back(child);
        }
    }
    if (gravity_dom_insert_before(doc, parent, child, ref) != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (has_bc) {
        maybe_run_inline_script(vm, doc, parent);
        run_post_insertion_steps(vm, doc, post_roots, true);
    }
    return JS_DupValue(ctx, argv[0]);
}

JSValue js_elem_replace_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "replaceChild requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* ncdoc = nullptr;
    GravityDocument* ocdoc = nullptr;
    std::shared_ptr<DetachedDocRc> rc, ncrc, ocrc;
    const GravityNodeId parent = resolve_doc_node(vm, this_val, &doc, &rc);
    if (is_attr_wrapper_js(ctx, argv[0])) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Attr nodes cannot be inserted");
    }
    GravityNodeId nc = resolve_doc_node(vm, argv[0], &ncdoc, &ncrc);
    const GravityNodeId oc = resolve_doc_node(vm, argv[1], &ocdoc, &ocrc);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID ||
        ncdoc == nullptr || nc == GRAVITY_NODE_INVALID ||
        ocdoc == nullptr || oc == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "replaceChild: argument is not a Node");
    }
    const GravityNodeKind pk = gravity_dom_node_kind(doc, parent);
    if (pk != GRAVITY_NODE_DOCUMENT && pk != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        pk != GRAVITY_NODE_SHADOW_ROOT && pk != GRAVITY_NODE_ELEMENT) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Parent cannot contain children");
    }
    if (doc == ncdoc && (nc == parent || gravity_dom_contains(doc, nc, parent))) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Ancestor cannot replace descendant");
    }
    if (doc != ocdoc || gravity_dom_node_parent(doc, oc) != parent) {
        return throw_dom_exception(ctx, "NotFoundError", "Old child is not a child of this node");
    }
    if (doc != ncdoc && !adopt_node_across_docs(vm, ctx, argv[0], ncdoc, ncrc, nc, doc, rc, &nc)) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
    }
    const bool has_bc = (!rc || rc->has_browsing_context);
    const bool old_conn = has_bc && is_node_connected_doc(doc, oc);
    const bool new_conn = has_bc && is_node_connected_doc(doc, nc);
    std::vector<GravityNodeId> post_roots;
    if (has_bc && !new_conn && is_node_connected_doc(doc, parent)) {
        if (gravity_dom_node_kind(doc, nc) == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            for (GravityNodeId fc = gravity_dom_node_first_child(doc, nc);
                 fc != GRAVITY_NODE_INVALID;
                 fc = gravity_dom_node_next_sibling(doc, fc)) {
                post_roots.push_back(fc);
            }
        } else {
            post_roots.push_back(nc);
        }
    }
    if (gravity_dom_replace_child(doc, parent, nc, oc) != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (old_conn) notify_subtree_connection(vm, doc, oc, false);
    if (has_bc) run_post_insertion_steps(vm, doc, post_roots, true);
    return JS_DupValue(ctx, argv[1]);
}

JSValue js_native_replace_children(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2 || !JS_IsArray(argv[1])) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId parent = resolve_doc_node(vm, argv[0], &doc, &rc);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "replaceChildren: invalid parent");
    }
    std::vector<GravityNodeId> nodes;
    JSValue len_v = JS_GetPropertyStr(ctx, argv[1], "length");
    uint32_t len = 0U;
    (void)JS_ToUint32(ctx, &len, len_v);
    JS_FreeValue(ctx, len_v);
    nodes.reserve(len);
    for (uint32_t i = 0U; i < len; ++i) {
        JSValue iv = JS_GetPropertyUint32(ctx, argv[1], i);
        if (is_attr_wrapper_js(ctx, iv)) {
            JS_FreeValue(ctx, iv);
            return throw_dom_exception(ctx, "HierarchyRequestError", "Attr nodes cannot be inserted");
        }
        GravityDocument* ndoc = nullptr;
        std::shared_ptr<DetachedDocRc> nrc;
        GravityNodeId nid = resolve_doc_node(vm, iv, &ndoc, &nrc);
        if (ndoc == nullptr || nid == GRAVITY_NODE_INVALID) {
            JS_FreeValue(ctx, iv);
            return JS_ThrowTypeError(ctx, "replaceChildren: argument is not a Node");
        }
        if (doc != ndoc && !adopt_node_across_docs(vm, ctx, iv, ndoc, nrc, nid, doc, rc, &nid)) {
            JS_FreeValue(ctx, iv);
            return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
        }
        JS_FreeValue(ctx, iv);
        nodes.push_back(nid);
    }
    const GravityStatus st = gravity_dom_replace_children(
        doc, parent, nodes.empty() ? nullptr : nodes.data(), nodes.size());
    if (st != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (!rc && is_node_connected_doc(doc, parent)) {
        std::vector<GravityNodeId> post_roots;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, parent);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            post_roots.push_back(c);
        }
        run_post_insertion_steps(vm, doc, post_roots, true);
        maybe_run_inline_script(vm, doc, parent);
    }
    return JS_UNDEFINED;
}

JSValue js_native_move_before(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "moveBefore requires (parent, node, child)");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* ndoc = nullptr;
    std::shared_ptr<DetachedDocRc> rc, nrc;
    const GravityNodeId parent = resolve_doc_node(vm, argv[0], &doc, &rc);
    const GravityNodeId node = resolve_doc_node(vm, argv[1], &ndoc, &nrc);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID ||
        ndoc == nullptr || node == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "moveBefore: argument is not a Node");
    }
    if (doc != ndoc) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Cannot moveBefore across documents");
    }
    GravityNodeId child = GRAVITY_NODE_INVALID;
    if (!JS_IsNull(argv[2]) && !JS_IsUndefined(argv[2])) {
        GravityDocument* cdoc = nullptr;
        std::shared_ptr<DetachedDocRc> crc;
        child = resolve_doc_node(vm, argv[2], &cdoc, &crc);
        if (cdoc != doc || child == GRAVITY_NODE_INVALID) {
            return throw_dom_exception(ctx, "NotFoundError", "Child not found in parent");
        }
    }
    const GravityStatus st = gravity_dom_move_before(doc, parent, node, child);
    if (st == GRAVITY_ERR_NOT_FOUND) {
        return throw_dom_exception(ctx, "NotFoundError", "Child not found in parent");
    }
    if (st != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid moveBefore hierarchy");
    }
    if (vm != nullptr && (!vm->custom_elements.empty() || !vm->scoped_custom_elements.empty()) &&
        is_node_connected_doc(doc, node)) {
        std::vector<GravityNodeId> mstk{node};
        while (!mstk.empty()) {
            const GravityNodeId mn = mstk.back();
            mstk.pop_back();
            if (gravity_dom_node_kind(doc, mn) == GRAVITY_NODE_ELEMENT) {
                if (!invoke_custom_reaction_ex(vm, doc, mn, "connectedMoveCallback", 0, nullptr)) {
                    (void)invoke_custom_reaction_ex(vm, doc, mn, "disconnectedCallback", 0, nullptr);
                    (void)invoke_custom_reaction_ex(vm, doc, mn, "connectedCallback", 0, nullptr);
                }
                const GravityNodeId sr = gravity_dom_shadow_root(doc, mn);
                if (sr != GRAVITY_NODE_INVALID) mstk.push_back(sr);
            }
            std::vector<GravityNodeId> kids;
            for (GravityNodeId c = gravity_dom_node_first_child(doc, mn);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                kids.push_back(c);
            }
            for (size_t i = kids.size(); i > 0U; --i) mstk.push_back(kids[i - 1U]);
        }
    }
    return JS_UNDEFINED;
}

JSValue wrap_new_detached_doc(JSContext* ctx,
                              QuickJsVmState* vm,
                              GravityDocument* doc,
                              bool is_xml,
                              std::string content_type);

JSValue js_elem_clone_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    const bool deep = (argc >= 1) && (JS_ToBool(ctx, argv[0]) > 0);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_DOCUMENT) {
        const bool is_xml = (rc != nullptr && rc->is_xml) || is_detached_doc_xml(vm, doc);
        const std::string ct = (rc != nullptr && !rc->content_type.empty()) ? rc->content_type
                                                                             : (is_xml ? "application/xml" : "text/html");
        GravityDocument* cloned_doc = gravity_document_create(
            vm != nullptr && vm->adapter != nullptr ? vm->adapter->allocator : nullptr, 0U);
        if (cloned_doc == nullptr) return JS_NULL;
        gravity_document_set_quirks_mode(cloned_doc, gravity_document_quirks_mode(doc));
        if (deep) {
            const GravityNodeId src_root = gravity_document_root(doc);
            const GravityNodeId dst_root = gravity_document_root(cloned_doc);
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, src_root);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                const GravityNodeId cpy = clone_subtree_into(vm, doc, ch, cloned_doc, true);
                if (cpy != GRAVITY_NODE_INVALID) (void)gravity_dom_append_child(cloned_doc, dst_root, cpy);
            }
        }
        JSValue cd = wrap_new_detached_doc(ctx, vm, cloned_doc, is_xml, ct);
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue xml_ctor = JS_GetPropertyStr(ctx, g, "XMLDocument");
        if (JS_IsFunction(ctx, xml_ctor) && JS_IsInstanceOf(ctx, this_val, xml_ctor) > 0) {
            JSValue xp = JS_GetPropertyStr(ctx, xml_ctor, "prototype");
            if (JS_IsObject(xp)) (void)JS_SetPrototype(ctx, cd, xp);
            JS_FreeValue(ctx, xp);
        }
        JS_FreeValue(ctx, xml_ctor);
        JS_FreeValue(ctx, g);
        return cd;
    }
    GravityNodeId out = GRAVITY_NODE_INVALID;
    if (gravity_dom_clone_node(doc, node, deep, &out) == GRAVITY_OK) {
        if (vm != nullptr) {
            std::vector<std::pair<GravityNodeId, GravityNodeId>> cp_stk{{node, out}};
            while (!cp_stk.empty()) {
                const auto pr = cp_stk.back();
                cp_stk.pop_back();
                const DetachedNodeKey sk = doc_node_key(doc, pr.first);
                const DetachedNodeKey dk = doc_node_key(doc, pr.second);
                if (vm->cdata_nodes.count(sk) > 0U) vm->cdata_nodes.insert(dk);
                if (auto uit = vm->cdata_utf16.find(sk); uit != vm->cdata_utf16.end()) {
                    vm->cdata_utf16.emplace(dk, uit->second);
                }
                if (auto pit = vm->elem_prefixes.find(sk); pit != vm->elem_prefixes.end()) {
                    vm->elem_prefixes.emplace(dk, pit->second);
                }
                if (auto nit = vm->elem_custom_ns_uri.find(sk); nit != vm->elem_custom_ns_uri.end()) {
                    vm->elem_custom_ns_uri.emplace(dk, nit->second);
                }
                if (auto ait = vm->attr_custom_ns.find(sk); ait != vm->attr_custom_ns.end()) {
                    vm->attr_custom_ns.emplace(dk, ait->second);
                }
                for (GravityNodeId c1 = gravity_dom_node_first_child(doc, pr.first),
                                   c2 = gravity_dom_node_first_child(doc, pr.second);
                     c1 != GRAVITY_NODE_INVALID && c2 != GRAVITY_NODE_INVALID;
                     c1 = gravity_dom_node_next_sibling(doc, c1),
                                   c2 = gravity_dom_node_next_sibling(doc, c2)) {
                    cp_stk.push_back({c1, c2});
                }
            }
        }
        return make_doc_node_js(ctx, doc, rc, out);
    }
    return JS_NULL;
}

JSValue js_elem_remove(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const bool was_conn = !rc && is_node_connected_doc(doc, node);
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
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId host = resolve_doc_node(vm, this_val, &doc, &rc);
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
    JSValue sv = JS_GetPropertyStr(ctx, argv[0], "slotAssignment");
    const std::string sa_s =
        (!JS_IsUndefined(sv) && !JS_IsNull(sv)) ? js_to_std_string(ctx, sv) : std::string{};
    JS_FreeValue(ctx, sv);
    JSValue dfv = JS_GetPropertyStr(ctx, argv[0], "delegatesFocus");
    const bool delegates_focus = (JS_ToBool(ctx, dfv) > 0);
    JS_FreeValue(ctx, dfv);
    JSValue clv = JS_GetPropertyStr(ctx, argv[0], "clonable");
    const bool clonable = (JS_ToBool(ctx, clv) > 0);
    JS_FreeValue(ctx, clv);
    const GravityShadowMode mode =
        (mode_s == "closed") ? GRAVITY_SHADOW_MODE_CLOSED : GRAVITY_SHADOW_MODE_OPEN;
    const GravityNodeId sr = gravity_dom_attach_shadow(doc, host, mode);
    if (sr == GRAVITY_NODE_INVALID) return JS_ThrowTypeError(ctx, "NotSupportedError");
    if (sa_s == "manual") {
        (void)gravity_dom_shadow_set_manual_slotting(doc, sr, true);
    }
    if (delegates_focus) {
        gravity_dom_shadow_set_delegates_focus(doc, sr, true);
    }
    if (clonable) {
        (void)gravity_dom_shadow_set_clonable(doc, sr, true);
    }
    if (vm != nullptr) {
        vm->node_creation_realm_id[doc_node_key(doc, sr)] = doc_realm_id(vm, doc);
    }
    return make_doc_node_js(ctx, doc, rc, sr);
}

JSValue js_elem_get_shadow_root(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNodeId sr = gravity_dom_shadow_root(doc, node);
    if (sr == GRAVITY_NODE_INVALID ||
        gravity_dom_shadow_mode(doc, sr) != GRAVITY_SHADOW_MODE_OPEN) {
        return JS_NULL;
    }
    return make_doc_node_js(ctx, doc, rc, sr);
}

JSValue js_elem_get_shadow_host(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeId host = gravity_dom_shadow_host(doc, node);
    return (host != GRAVITY_NODE_INVALID) ? make_doc_node_js(ctx, doc, rc, host) : JS_UNDEFINED;
}

JSValue js_elem_get_shadow_mode(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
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
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string target_id = js_to_std_string(ctx, argv[0]);
    if (target_id.empty()) return JS_NULL;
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
                return make_doc_node_js(ctx, doc, rc, nid);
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
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string sel_str = js_to_std_string(ctx, argv[0]);
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel) != GRAVITY_OK ||
        sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    const GravityNodeId match = gravity_css_query_selector(sel, doc, root);
    gravity_css_selector_destroy(sel);
    return make_doc_node_js(ctx, doc, rc, match);
}

JSValue query_all_to_js_array(JSContext* ctx,
                              const GravityDocument* doc,
                              const std::shared_ptr<DetachedDocRc>& rc,
                              GravityNodeId root,
                              const std::string& sel_str) {
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr) return arr;
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel) != GRAVITY_OK ||
        sel == nullptr) {
        JS_FreeValue(ctx, arr);
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    GravityNodeId* nodes = nullptr;
    size_t count = 0U;
    if (gravity_css_query_selector_all(sel, doc, root, nullptr, &nodes, &count) == GRAVITY_OK) {
        for (size_t i = 0U; i < count; ++i) {
            JS_SetPropertyUint32(
                ctx, arr, static_cast<uint32_t>(i),
                make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, nodes[i]));
        }
        gravity_css_node_list_free(nullptr, nodes);
    }
    gravity_css_selector_destroy(sel);
    return arr;
}

JSValue js_elem_query_selector_all(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    return query_all_to_js_array(ctx, doc, rc, root, js_to_std_string(ctx, argv[0]));
}

JSValue js_elem_get_by_tag(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr) {
        doc = resolve_this_doc(vm, this_val, &rc);
        if (doc != nullptr) root = gravity_document_root(doc);
    }
    return collect_by_tag_js(ctx, doc, rc, root, false, false, GRAVITY_NS_NONE,
                             js_to_std_string(ctx, argv[0]));
}

JSValue js_elem_get_by_tag_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr) {
        doc = resolve_this_doc(vm, this_val, &rc);
        if (doc != nullptr) root = gravity_document_root(doc);
    }
    bool ns_wc = false;
    const GravityNamespace tns = parse_ns_uri(ctx, argv[0], &ns_wc);
    return collect_by_tag_js(ctx, doc, rc, root, true, ns_wc, tns,
                             js_to_std_string(ctx, argv[1]));
}

JSValue js_elem_contains(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* odoc = nullptr;
    const GravityNodeId root = resolve_doc_node(vm, this_val, &doc);
    const GravityNodeId other = resolve_doc_node(vm, argv[0], &odoc);
    if (doc == nullptr || odoc != doc || root == GRAVITY_NODE_INVALID || other == GRAVITY_NODE_INVALID) {
        return JS_FALSE;
    }
    return JS_NewBool(ctx, gravity_dom_contains(doc, root, other));
}

JSValue js_node_normalize(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue on_norm_rm = JS_GetPropertyStr(ctx, g, "_gravityOnPreRemove");
    JSValue on_norm_merge = JS_GetPropertyStr(ctx, g, "_gravityOnNormMerge");
    JS_FreeValue(ctx, g);
    auto child_idx_of = [&](GravityNodeId p, GravityNodeId t) -> uint32_t {
        uint32_t idx = 0U;
        for (GravityNodeId x = gravity_dom_node_first_child(doc, p);
             x != GRAVITY_NODE_INVALID;
             x = gravity_dom_node_next_sibling(doc, x)) {
            if (x == t) return idx;
            ++idx;
        }
        return idx;
    };
    std::vector<GravityNodeId> stk{node};
    while (!stk.empty()) {
        const GravityNodeId cur = stk.back();
        stk.pop_back();
        GravityNodeId ch = gravity_dom_node_first_child(doc, cur);
        while (ch != GRAVITY_NODE_INVALID) {
            const GravityNodeId nxt = gravity_dom_node_next_sibling(doc, ch);
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT && !is_cdata_node(vm, doc, ch)) {
                const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
                if (sp.length == 0U) {
                    if (JS_IsFunction(ctx, on_norm_rm)) {
                        JSValue pjs = make_doc_node_js(ctx, doc, rc, cur);
                        JSValue cjs = make_doc_node_js(ctx, doc, rc, ch);
                        JSValue ijs = JS_NewUint32(ctx, child_idx_of(cur, ch));
                        JSValueConst a[3] = {pjs, cjs, ijs};
                        JS_FreeValue(ctx, JS_Call(ctx, on_norm_rm, JS_UNDEFINED, 3, a));
                        JS_FreeValue(ctx, pjs); JS_FreeValue(ctx, cjs); JS_FreeValue(ctx, ijs);
                    }
                    (void)gravity_dom_remove_child(doc, ch);
                    ch = nxt;
                    continue;
                }
                while (true) {
                    const GravityNodeId adj = gravity_dom_node_next_sibling(doc, ch);
                    if (adj == GRAVITY_NODE_INVALID ||
                        gravity_dom_node_kind(doc, adj) != GRAVITY_NODE_TEXT ||
                        is_cdata_node(vm, doc, adj)) {
                        break;
                    }
                    const size_t prev_len = gravity_dom_node_text(doc, ch).length;
                    const uint32_t adj_idx = child_idx_of(cur, adj);
                    const GravityStrSpan asp = gravity_dom_node_text(doc, adj);
                    if (asp.length > 0U && asp.data != nullptr) {
                        (void)gravity_dom_character_data_append(doc, ch, asp.data, asp.length);
                    }
                    if (JS_IsFunction(ctx, on_norm_merge)) {
                        JSValue pjs = make_doc_node_js(ctx, doc, rc, cur);
                        JSValue chjs = make_doc_node_js(ctx, doc, rc, ch);
                        JSValue ljs = JS_NewUint32(ctx, static_cast<uint32_t>(prev_len));
                        JSValue ajs = JS_NewUint32(ctx, adj_idx);
                        JSValue adjjs = make_doc_node_js(ctx, doc, rc, adj);
                        JSValueConst args5[5] = {pjs, chjs, ljs, adjjs, ajs};
                        JS_FreeValue(ctx, JS_Call(ctx, on_norm_merge, JS_UNDEFINED, 5, args5));
                        JS_FreeValue(ctx, pjs); JS_FreeValue(ctx, chjs); JS_FreeValue(ctx, ljs);
                        JS_FreeValue(ctx, ajs); JS_FreeValue(ctx, adjjs);
                    }
                    (void)gravity_dom_remove_child(doc, adj);
                }
                ch = gravity_dom_node_next_sibling(doc, ch);
            } else {
                stk.push_back(ch);
                ch = nxt;
            }
        }
    }
    JS_FreeValue(ctx, on_norm_rm);
    JS_FreeValue(ctx, on_norm_merge);
    return JS_UNDEFINED;
}

JSValue js_node_is_same_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* d1 = nullptr;
    GravityDocument* d2 = nullptr;
    const GravityNodeId n1 = resolve_doc_node(vm, this_val, &d1);
    const GravityNodeId n2 = resolve_doc_node(vm, argv[0], &d2);
    return JS_NewBool(ctx, d1 != nullptr && d1 == d2 && n1 != GRAVITY_NODE_INVALID && n1 == n2);
}

bool nodes_structurally_equal(const QuickJsVmState* vm,
                              const GravityDocument* d1,
                              GravityNodeId n1,
                              const GravityDocument* d2,
                              GravityNodeId n2) {
    struct Pair { GravityNodeId a; GravityNodeId b; };
    std::vector<Pair> stk;
    stk.push_back({n1, n2});
    while (!stk.empty()) {
        const auto cur = stk.back();
        stk.pop_back();
        const GravityNodeKind k1 = gravity_dom_node_kind(d1, cur.a);
        const GravityNodeKind k2 = gravity_dom_node_kind(d2, cur.b);
        if (k1 != k2) return false;
        if (k1 == GRAVITY_NODE_TEXT && is_cdata_node(vm, d1, cur.a) != is_cdata_node(vm, d2, cur.b)) {
            return false;
        }
        if (k1 == GRAVITY_NODE_ELEMENT) {
            if (gravity_dom_node_namespace(d1, cur.a) != gravity_dom_node_namespace(d2, cur.b)) return false;
            if (vm != nullptr) {
                auto get_epfx = [&](const GravityDocument* d, GravityNodeId n) -> std::string_view {
                    auto it = vm->elem_prefixes.find(doc_node_key(d, n));
                    return it != vm->elem_prefixes.end() ? std::string_view(it->second) : std::string_view{};
                };
                auto get_ecns = [&](const GravityDocument* d, GravityNodeId n) -> std::string_view {
                    auto it = vm->elem_custom_ns_uri.find(doc_node_key(d, n));
                    return it != vm->elem_custom_ns_uri.end() ? std::string_view(it->second) : std::string_view{};
                };
                if (get_epfx(d1, cur.a) != get_epfx(d2, cur.b)) return false;
                if (get_ecns(d1, cur.a) != get_ecns(d2, cur.b)) return false;
            }
            const GravityStrSpan s1 = gravity_dom_node_tag_name(d1, cur.a);
            const GravityStrSpan s2 = gravity_dom_node_tag_name(d2, cur.b);
            if (std::string_view(s1.data ? s1.data : "", s1.length) !=
                std::string_view(s2.data ? s2.data : "", s2.length)) return false;
            const size_t ac1 = gravity_dom_element_attr_count(d1, cur.a);
            const size_t ac2 = gravity_dom_element_attr_count(d2, cur.b);
            if (ac1 != ac2) return false;
            for (size_t i = 0U; i < ac1; ++i) {
                GravityAttrView a1{};
                if (!gravity_dom_element_attr_at(d1, cur.a, i, &a1)) return false;
                const std::string ns1 = find_attr_ns_str(vm, d1, cur.a, a1);
                bool matched = false;
                for (size_t j = 0U; j < ac2; ++j) {
                    GravityAttrView a2{};
                    if (!gravity_dom_element_attr_at(d2, cur.b, j, &a2)) continue;
                    if (a1.ns == a2.ns &&
                        ns1 == find_attr_ns_str(vm, d2, cur.b, a2) &&
                        std::string_view(a1.name_str.data ? a1.name_str.data : "", a1.name_str.length) ==
                            std::string_view(a2.name_str.data ? a2.name_str.data : "", a2.name_str.length) &&
                        std::string_view(a1.value.data ? a1.value.data : "", a1.value.length) ==
                            std::string_view(a2.value.data ? a2.value.data : "", a2.value.length)) {
                        matched = true;
                        break;
                    }
                }
                if (!matched) return false;
            }
        } else if (k1 == GRAVITY_NODE_TEXT || k1 == GRAVITY_NODE_COMMENT) {
            const GravityStrSpan t1 = gravity_dom_node_text(d1, cur.a);
            const GravityStrSpan t2 = gravity_dom_node_text(d2, cur.b);
            if (std::string_view(t1.data ? t1.data : "", t1.length) !=
                std::string_view(t2.data ? t2.data : "", t2.length)) return false;
        } else if (k1 == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            GravityStrSpan tg1{}, dt1{}, tg2{}, dt2{};
            (void)gravity_dom_pi_info(d1, cur.a, &tg1, &dt1);
            (void)gravity_dom_pi_info(d2, cur.b, &tg2, &dt2);
            if (std::string_view(tg1.data ? tg1.data : "", tg1.length) !=
                    std::string_view(tg2.data ? tg2.data : "", tg2.length) ||
                std::string_view(dt1.data ? dt1.data : "", dt1.length) !=
                    std::string_view(dt2.data ? dt2.data : "", dt2.length)) return false;
        } else if (k1 == GRAVITY_NODE_DOCUMENT_TYPE) {
            GravityDoctypeView dv1{}, dv2{};
            (void)gravity_dom_doctype_info(d1, cur.a, &dv1);
            (void)gravity_dom_doctype_info(d2, cur.b, &dv2);
            if (std::string_view(dv1.name.data ? dv1.name.data : "", dv1.name.length) !=
                    std::string_view(dv2.name.data ? dv2.name.data : "", dv2.name.length) ||
                std::string_view(dv1.public_id.data ? dv1.public_id.data : "", dv1.public_id.length) !=
                    std::string_view(dv2.public_id.data ? dv2.public_id.data : "", dv2.public_id.length) ||
                std::string_view(dv1.system_id.data ? dv1.system_id.data : "", dv1.system_id.length) !=
                    std::string_view(dv2.system_id.data ? dv2.system_id.data : "", dv2.system_id.length)) {
                return false;
            }
        }
        GravityNodeId c1 = gravity_dom_node_first_child(d1, cur.a);
        GravityNodeId c2 = gravity_dom_node_first_child(d2, cur.b);
        while (c1 != GRAVITY_NODE_INVALID && c2 != GRAVITY_NODE_INVALID) {
            stk.push_back({c1, c2});
            c1 = gravity_dom_node_next_sibling(d1, c1);
            c2 = gravity_dom_node_next_sibling(d2, c2);
        }
        if (c1 != c2) return false;
    }
    return true;
}

JSValue js_node_is_equal_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* d1 = nullptr;
    GravityDocument* d2 = nullptr;
    const GravityNodeId n1 = resolve_doc_node(vm, this_val, &d1);
    const GravityNodeId n2 = resolve_doc_node(vm, argv[0], &d2);
    if (d1 == nullptr || d2 == nullptr || n1 == GRAVITY_NODE_INVALID || n2 == GRAVITY_NODE_INVALID) {
        return JS_FALSE;
    }
    return JS_NewBool(ctx, nodes_structurally_equal(vm, d1, n1, d2, n2));
}

JSValue make_mutation_node_js(JSContext* jctx,
                              QuickJsVmState* vm,
                              GravityDocument* doc,
                              const std::shared_ptr<DetachedDocRc>& rc,
                              GravityNodeId node);

JSValue js_node_get_root_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    bool composed = false;
    if (argc >= 1 && JS_IsObject(argv[0])) {
        JSValue cv = JS_GetPropertyStr(ctx, argv[0], "composed");
        composed = (JS_ToBool(ctx, cv) > 0);
        JS_FreeValue(ctx, cv);
    }
    if (node == gravity_document_root(doc)) {
        return JS_DupValue(ctx, this_val);
    }
    GravityNodeId cur = node;
    while (true) {
        const GravityNodeId p = gravity_dom_node_parent(doc, cur);
        if (p != GRAVITY_NODE_INVALID) { cur = p; continue; }
        if (composed && gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_SHADOW_ROOT) {
            const GravityNodeId host = gravity_dom_shadow_host(doc, cur);
            if (host != GRAVITY_NODE_INVALID) { cur = host; continue; }
        }
        break;
    }
    return make_doc_node_js(ctx, doc, rc, cur);
}

JSValue js_node_get_owner_document(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    if (node == gravity_document_root(doc)) return JS_NULL;
    if (!rc || doc == get_host_doc(vm)) {
        if (vm != nullptr && !JS_IsUndefined(vm->host_doc_obj)) {
            return JS_DupValue(ctx, vm->host_doc_obj);
        }
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue d = JS_GetPropertyStr(ctx, global, "document");
        JS_FreeValue(ctx, global);
        return d;
    }
    return make_mutation_node_js(ctx, vm, doc, rc, gravity_document_root(doc));
}

JSValue js_node_compare_document_position(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "compareDocumentPosition requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* d1 = nullptr;
    GravityDocument* d2 = nullptr;
    const GravityNodeId n1 = resolve_doc_node(vm, this_val, &d1);
    const GravityNodeId n2 = resolve_doc_node(vm, argv[0], &d2);
    if (d1 == nullptr || d2 == nullptr || n1 == GRAVITY_NODE_INVALID || n2 == GRAVITY_NODE_INVALID) {
        return JS_NewUint32(ctx, kDocPosDisconnected | kDocPosImplSpecific |
                                     (n1 > n2 ? kDocPosPreceding : kDocPosFollowing));
    }
    if (d1 == d2 && n1 == n2) return JS_NewUint32(ctx, 0U);
    if (d1 != d2) {
        return JS_NewUint32(ctx, kDocPosDisconnected | kDocPosImplSpecific |
                                     (d1 > d2 ? kDocPosPreceding : kDocPosFollowing));
    }
    std::vector<GravityNodeId> p1, p2;
    for (GravityNodeId c = n1; c != GRAVITY_NODE_INVALID; c = gravity_dom_node_parent(d1, c)) p1.push_back(c);
    for (GravityNodeId c = n2; c != GRAVITY_NODE_INVALID; c = gravity_dom_node_parent(d1, c)) p2.push_back(c);
    if (p1.back() != p2.back()) {
        return JS_NewUint32(ctx, kDocPosDisconnected | kDocPosImplSpecific |
                                     (p1.back() > p2.back() ? kDocPosPreceding : kDocPosFollowing));
    }
    size_t i1 = p1.size(), i2 = p2.size();
    while (i1 > 0U && i2 > 0U && p1[i1 - 1U] == p2[i2 - 1U]) { --i1; --i2; }
    if (i1 == 0U) return JS_NewUint32(ctx, kDocPosContainedBy | kDocPosFollowing);
    if (i2 == 0U) return JS_NewUint32(ctx, kDocPosContains | kDocPosPreceding);
    const GravityNodeId a1 = p1[i1 - 1U];
    const GravityNodeId a2 = p2[i2 - 1U];
    for (GravityNodeId ch = gravity_dom_node_next_sibling(d1, a1);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(d1, ch)) {
        if (ch == a2) return JS_NewUint32(ctx, kDocPosFollowing);
    }
    return JS_NewUint32(ctx, kDocPosPreceding);
}

JSValue js_elem_insert_adjacent_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "insertAdjacentText requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const std::string where = js_to_std_string(ctx, argv[0]);
    const std::string data = js_to_std_string(ctx, argv[1]);
    const GravityNodeId tn = gravity_dom_create_text(doc, data.data(), data.size());
    if (tn == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeId p = gravity_dom_node_parent(doc, node);
    GravityStatus ist = GRAVITY_ERR_INVALID_STATE;
    if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"beforebegin", 11U})) {
        if (p == GRAVITY_NODE_INVALID) return throw_dom_exception(ctx, "HierarchyRequestError", "No parent");
        ist = gravity_dom_insert_before(doc, p, tn, node);
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"afterbegin", 10U})) {
        ist = gravity_dom_insert_before(doc, node, tn, gravity_dom_node_first_child(doc, node));
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"beforeend", 9U})) {
        ist = gravity_dom_append_child(doc, node, tn);
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"afterend", 8U})) {
        if (p == GRAVITY_NODE_INVALID) return throw_dom_exception(ctx, "HierarchyRequestError", "No parent");
        ist = gravity_dom_insert_before(doc, p, tn, gravity_dom_node_next_sibling(doc, node));
    } else {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid insertAdjacentText position");
    }
    if (ist != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    return JS_UNDEFINED;
}

JSValue js_elem_insert_adjacent_element(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "insertAdjacentElement requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    GravityDocument* cdoc = nullptr;
    std::shared_ptr<DetachedDocRc> rc, crc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    GravityNodeId el = resolve_doc_node(vm, argv[1], &cdoc, &crc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID || cdoc == nullptr || el == GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "insertAdjacentElement requires Element");
    }
    if (doc != cdoc && !adopt_node_across_docs(vm, ctx, argv[1], cdoc, crc, el, doc, rc, &el)) {
        return JS_NULL;
    }
    const std::string where = js_to_std_string(ctx, argv[0]);
    const GravityNodeId p = gravity_dom_node_parent(doc, node);
    GravityStatus ist = GRAVITY_ERR_INVALID_STATE;
    if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"beforebegin", 11U})) {
        if (p == GRAVITY_NODE_INVALID) return JS_NULL;
        ist = gravity_dom_insert_before(doc, p, el, node);
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"afterbegin", 10U})) {
        ist = gravity_dom_insert_before(doc, node, el, gravity_dom_node_first_child(doc, node));
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"beforeend", 9U})) {
        ist = gravity_dom_append_child(doc, node, el);
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"afterend", 8U})) {
        if (p == GRAVITY_NODE_INVALID) return JS_NULL;
        ist = gravity_dom_insert_before(doc, p, el, gravity_dom_node_next_sibling(doc, node));
    } else {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid insertAdjacentElement position");
    }
    if (ist != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    return JS_DupValue(ctx, argv[1]);
}

JSValue js_elem_insert_adjacent_html(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "insertAdjacentHTML requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const std::string where = js_to_std_string(ctx, argv[0]);
    const std::string html = js_to_std_string(ctx, argv[1]);
    GravityNodeId target_parent = node;
    GravityNodeId ref = GRAVITY_NODE_INVALID;
    if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"beforebegin", 11U})) {
        target_parent = gravity_dom_node_parent(doc, node);
        ref = node;
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"afterbegin", 10U})) {
        ref = gravity_dom_node_first_child(doc, node);
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"beforeend", 9U})) {
        ref = GRAVITY_NODE_INVALID;
    } else if (gravity_str_eq_ascii_ci({where.data(), where.size()}, {"afterend", 8U})) {
        target_parent = gravity_dom_node_parent(doc, node);
        ref = gravity_dom_node_next_sibling(doc, node);
    } else {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid insertAdjacentHTML position");
    }
    if (target_parent == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    GravityNodeId tmp = GRAVITY_NODE_INVALID;
    GravityHtmlParseOptions opts = gravity_html_default_options();
    if (gravity_html_parse_fragment_utf8(
            doc, target_parent, html.data(), html.size(), &opts, &tmp) != GRAVITY_OK ||
        tmp == GRAVITY_NODE_INVALID) {
        return JS_UNDEFINED;
    }
    while (true) {
        const GravityNodeId ch = gravity_dom_node_first_child(doc, tmp);
        if (ch == GRAVITY_NODE_INVALID) break;
        (void)gravity_dom_insert_before(doc, target_parent, ch, ref);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_has_child_nodes(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    return JS_NewBool(ctx, gravity_dom_node_first_child(doc, node) != GRAVITY_NODE_INVALID);
}

JSValue js_elem_matches(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return JS_FALSE;
    }
    const std::string s = js_to_std_string(ctx, argv[0]);
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(s.data(), s.size(), nullptr, &sel) != GRAVITY_OK || sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    const bool hit = gravity_css_selector_matches_scoped(sel, doc, node, node);
    gravity_css_selector_destroy(sel);
    return JS_NewBool(ctx, hit);
}

JSValue js_elem_closest(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "closest requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId start_node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || start_node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, start_node) != GRAVITY_NODE_ELEMENT) {
        return JS_NULL;
    }
    const std::string s = js_to_std_string(ctx, argv[0]);
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(s.data(), s.size(), nullptr, &sel) != GRAVITY_OK || sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    GravityNodeId hit = GRAVITY_NODE_INVALID;
    for (GravityNodeId cur = start_node; cur != GRAVITY_NODE_INVALID; cur = gravity_dom_node_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) break;
        if (gravity_css_selector_matches_scoped(sel, doc, cur, start_node)) {
            hit = cur;
            break;
        }
    }
    gravity_css_selector_destroy(sel);
    return hit != GRAVITY_NODE_INVALID ? make_doc_node_js(ctx, doc, rc, hit) : JS_NULL;
}

JSValue js_elem_get_client_rects(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    JSValue arr = JS_NewArray(ctx);
    if (vm == nullptr || vm->host.get_client_rects == nullptr || node == GRAVITY_NODE_INVALID) {
        return arr;
    }
    const size_t n = vm->host.get_client_rects(node, nullptr, 0U, vm->host.host_ctx);
    if (n == 0U) return arr;
    std::vector<float> quads(n * 4U, 0.0F);
    const size_t got = vm->host.get_client_rects(node, quads.data(), n, vm->host.host_ctx);
    for (size_t i = 0U; i < got; ++i) {
        const float* r = &quads[i * 4U];
        JSValue obj = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, obj, "x", JS_NewFloat64(ctx, r[0]));
        JS_SetPropertyStr(ctx, obj, "y", JS_NewFloat64(ctx, r[1]));
        JS_SetPropertyStr(ctx, obj, "left", JS_NewFloat64(ctx, r[0]));
        JS_SetPropertyStr(ctx, obj, "top", JS_NewFloat64(ctx, r[1]));
        JS_SetPropertyStr(ctx, obj, "width", JS_NewFloat64(ctx, r[2]));
        JS_SetPropertyStr(ctx, obj, "height", JS_NewFloat64(ctx, r[3]));
        JS_SetPropertyStr(ctx, obj, "right", JS_NewFloat64(ctx, r[0] + r[2]));
        JS_SetPropertyStr(ctx, obj, "bottom", JS_NewFloat64(ctx, r[1] + r[3]));
        JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), obj);
    }
    return arr;
}

JSValue js_elem_get_bounding_rect(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    double r[4]{0.0, 0.0, 0.0, 0.0};
    if (vm != nullptr && node != GRAVITY_NODE_INVALID) {
        if (doc != nullptr && vm->host.get_doc_bounding_rect_f64 != nullptr) {
            (void)vm->host.get_doc_bounding_rect_f64(doc, node, r, vm->host.host_ctx);
        } else if (vm->host.get_bounding_rect_f64 != nullptr) {
            (void)vm->host.get_bounding_rect_f64(node, r, vm->host.host_ctx);
        } else if (vm->host.get_bounding_rect != nullptr) {
            float rf[4]{0.0F, 0.0F, 0.0F, 0.0F};
            if (vm->host.get_bounding_rect(node, rf, vm->host.host_ctx)) {
                for (size_t i = 0U; i < 4U; ++i) r[i] = static_cast<double>(rf[i]);
            }
        }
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
    GravityDocument* doc = nullptr;
    const GravityNodeId n = resolve_doc_node(vm, this_val, &doc);
    if (vm == nullptr || n == GRAVITY_NODE_INVALID) return JS_NewFloat64(ctx, 0.0);
    if (doc != nullptr && doc != get_host_doc(vm) && vm->host.get_doc_bounding_rect_f64 != nullptr) {
        double d[4]{};
        if (vm->host.get_doc_bounding_rect_f64(doc, n, d, vm->host.host_ctx)) {
            return JS_NewFloat64(ctx, d[2]);
        }
    }
    float r[4]{};
    if (vm->host.get_offset_metrics != nullptr) {
        GravityNodeId op = GRAVITY_NODE_INVALID;
        if (vm->host.get_offset_metrics(n, &op, r, vm->host.host_ctx)) return JS_NewFloat64(ctx, r[2]);
    }
    if (vm->host.get_bounding_rect != nullptr) {
        (void)vm->host.get_bounding_rect(n, r, vm->host.host_ctx);
    }
    return JS_NewFloat64(ctx, r[2]);
}

JSValue js_elem_offset_height(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId n = resolve_doc_node(vm, this_val, &doc);
    if (vm == nullptr || n == GRAVITY_NODE_INVALID) return JS_NewFloat64(ctx, 0.0);
    if (doc != nullptr && doc != get_host_doc(vm) && vm->host.get_doc_bounding_rect_f64 != nullptr) {
        double d[4]{};
        if (vm->host.get_doc_bounding_rect_f64(doc, n, d, vm->host.host_ctx)) {
            return JS_NewFloat64(ctx, d[3]);
        }
    }
    float r[4]{};
    double h_out = 0.0;
    bool have_h = false;
    if (vm->host.get_offset_metrics != nullptr) {
        GravityNodeId op = GRAVITY_NODE_INVALID;
        if (vm->host.get_offset_metrics(n, &op, r, vm->host.host_ctx)) {
            h_out = static_cast<double>(r[3]);
            have_h = true;
        }
    }
    if (!have_h && vm->host.get_bounding_rect != nullptr) {
        if (vm->host.get_bounding_rect(n, r, vm->host.host_ctx)) {
            h_out = static_cast<double>(r[3]);
            have_h = true;
        }
    }
    return JS_NewFloat64(ctx, std::round(h_out));
}

JSValue js_elem_offset_parent(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId n = resolve_doc_node(vm, this_val, &doc);
    if (vm == nullptr || doc == nullptr || n == GRAVITY_NODE_INVALID) return JS_NULL;
    if (vm->host.get_offset_metrics != nullptr) {
        GravityNodeId op = GRAVITY_NODE_INVALID;
        float ltwh[4]{};
        if (vm->host.get_offset_metrics(n, &op, ltwh, vm->host.host_ctx) &&
            op != GRAVITY_NODE_INVALID) {
            return make_doc_node_js(ctx, doc, {}, op);
        }
        return JS_NULL;
    }
    const GravityNodeId par = gravity_dom_node_parent(doc, n);
    return (par != GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, par) == GRAVITY_NODE_ELEMENT)
               ? make_doc_node_js(ctx, doc, {}, par)
               : JS_NULL;
}

JSValue js_elem_offset_left(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    float r[4]{};
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm == nullptr || n == GRAVITY_NODE_INVALID) return JS_NewFloat64(ctx, 0.0);
    if (vm->host.get_offset_metrics != nullptr) {
        GravityNodeId op = GRAVITY_NODE_INVALID;
        if (vm->host.get_offset_metrics(n, &op, r, vm->host.host_ctx)) return JS_NewFloat64(ctx, r[0]);
    }
    if (vm->host.get_bounding_rect == nullptr) return JS_NewFloat64(ctx, 0.0);
    (void)vm->host.get_bounding_rect(n, r, vm->host.host_ctx);
    return JS_NewFloat64(ctx, r[0]);
}

JSValue js_elem_offset_top(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    float r[4]{};
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm == nullptr || n == GRAVITY_NODE_INVALID) return JS_NewFloat64(ctx, 0.0);
    if (vm->host.get_offset_metrics != nullptr) {
        GravityNodeId op = GRAVITY_NODE_INVALID;
        if (vm->host.get_offset_metrics(n, &op, r, vm->host.host_ctx)) return JS_NewFloat64(ctx, r[1]);
    }
    if (vm->host.get_bounding_rect == nullptr) return JS_NewFloat64(ctx, 0.0);
    (void)vm->host.get_bounding_rect(n, r, vm->host.host_ctx);
    return JS_NewFloat64(ctx, r[1]);
}

template <size_t kIdx>
JSValue js_elem_scroll_client_metric(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId n = (vm != nullptr) ? resolve_doc_node(vm, this_val, &doc) : GRAVITY_NODE_INVALID;
    if (vm != nullptr && n != GRAVITY_NODE_INVALID) {
        float m[8]{};
        if (doc != nullptr && vm->host.get_doc_scroll_client_metrics != nullptr &&
            vm->host.get_doc_scroll_client_metrics(doc, n, m, vm->host.host_ctx)) {
            return JS_NewFloat64(ctx, m[kIdx]);
        }
        if (vm->host.get_scroll_client_metrics != nullptr &&
            vm->host.get_scroll_client_metrics(n, m, vm->host.host_ctx)) {
            return JS_NewFloat64(ctx, m[kIdx]);
        }
    }
    if constexpr (kIdx >= 2U) {
        if (vm != nullptr && n != GRAVITY_NODE_INVALID) {
            if (doc != nullptr && vm->host.get_doc_bounding_rect_f64 != nullptr) {
                double dr[4]{};
                if (vm->host.get_doc_bounding_rect_f64(doc, n, dr, vm->host.host_ctx)) {
                    return JS_NewFloat64(ctx, dr[(kIdx % 2U == 0U) ? 2 : 3]);
                }
            }
            if (vm->host.get_bounding_rect != nullptr) {
                float r[4]{};
                if (vm->host.get_bounding_rect(n, r, vm->host.host_ctx)) {
                    return JS_NewFloat64(ctx, r[(kIdx % 2U == 0U) ? 2 : 3]);
                }
            }
        }
    }
    return JS_NewFloat64(ctx, 0.0);
}

JSValue js_elem_get_scroll_left(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    float x = 0.0F, y = 0.0F;
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.scroll_element != nullptr) {
        (void)vm->host.scroll_element(n, false, &x, &y, vm->host.host_ctx);
    }
    return JS_NewFloat64(ctx, x);
}

JSValue js_elem_set_scroll_left(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    double xv = 0.0;
    (void)JS_ToFloat64(ctx, &xv, argv[0]);
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.scroll_element != nullptr) {
        float x = 0.0F, y = 0.0F;
        (void)vm->host.scroll_element(n, false, &x, &y, vm->host.host_ctx);
        x = std::max(0.0F, static_cast<float>(xv));
        (void)vm->host.scroll_element(n, true, &x, &y, vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_scroll_top(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    float x = 0.0F, y = 0.0F;
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.scroll_element != nullptr) {
        (void)vm->host.scroll_element(n, false, &x, &y, vm->host.host_ctx);
    }
    return JS_NewFloat64(ctx, y);
}

JSValue js_elem_set_scroll_top(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    double yv = 0.0;
    (void)JS_ToFloat64(ctx, &yv, argv[0]);
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.scroll_element != nullptr) {
        float x = 0.0F, y = 0.0F;
        (void)vm->host.scroll_element(n, false, &x, &y, vm->host.host_ctx);
        y = std::max(0.0F, static_cast<float>(yv));
        (void)vm->host.scroll_element(n, true, &x, &y, vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_scroll_into_view(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    bool align_top = true;
    if (argc >= 1 && JS_IsBool(argv[0])) {
        align_top = (JS_ToBool(ctx, argv[0]) != 0);
    } else if (argc >= 1 && JS_IsObject(argv[0])) {
        JSValue blk = JS_GetPropertyStr(ctx, argv[0], "block");
        if (JS_IsString(blk)) {
            const std::string bs = js_to_std_string(ctx, blk);
            if (bs == "nearest" || bs == "center") align_top = false;
        }
        JS_FreeValue(ctx, blk);
    }
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.scroll_node_into_view != nullptr) {
        (void)vm->host.scroll_node_into_view(n, align_top, vm->host.host_ctx);
        return JS_UNDEFINED;
    }
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.get_bounding_rect != nullptr &&
        vm->host.scroll_element != nullptr) {
        float r[4]{};
        if (vm->host.get_bounding_rect(n, r, vm->host.host_ctx)) {
            float sx = 0.0F, sy = 0.0F;
            (void)vm->host.scroll_element(GRAVITY_NODE_INVALID, false, &sx, &sy, vm->host.host_ctx);
            sy = std::max(0.0F, sy + r[1]);
            (void)vm->host.scroll_element(GRAVITY_NODE_INVALID, true, &sx, &sy, vm->host.host_ctx);
        }
    }
    return JS_UNDEFINED;
}

bool is_area_element_focusable(const GravityDocument* doc, GravityNodeId area_node) {
    if (doc == nullptr || area_node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, area_node) != GRAVITY_NODE_ELEMENT ||
        gravity_dom_node_namespace(doc, area_node) != GRAVITY_NS_HTML ||
        gravity_dom_node_local_name(doc, area_node) != GRAVITY_ATOM_AREA) {
        return true;
    }
    GravityStrSpan href_sp{};
    if (!elem_get_attr_ci(doc, area_node, "href", &href_sp)) return false;
    const GravityNodeId tree_root = gravity_dom_tree_root(doc, area_node);
    GravityNodeId map_node = GRAVITY_NODE_INVALID;
    for (GravityNodeId cur = gravity_dom_node_parent(doc, area_node);
         cur != GRAVITY_NODE_INVALID && gravity_dom_tree_root(doc, cur) == tree_root;
         cur = gravity_dom_node_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, cur) == GRAVITY_NS_HTML &&
            gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, cur), {"map", 3U})) {
            map_node = cur;
            break;
        }
    }
    if (map_node == GRAVITY_NODE_INVALID) return false;
    GravityStrSpan nm_sp{};
    if (!elem_get_attr_ci(doc, map_node, "name", &nm_sp) || nm_sp.length == 0U) {
        if (!elem_get_attr_ci(doc, map_node, "id", &nm_sp) || nm_sp.length == 0U) return false;
    }
    const std::string map_ref = "#" + std::string(nm_sp.data, nm_sp.length);
    std::vector<GravityNodeId> stk{tree_root};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(doc, nid) == GRAVITY_ATOM_IMG) {
            GravityStrSpan um_sp{};
            if (elem_get_attr_ci(doc, nid, "usemap", &um_sp) && um_sp.data != nullptr &&
                std::string_view(um_sp.data, um_sp.length) == map_ref) {
                return true;
            }
        }
        for (GravityNodeId c = gravity_dom_node_first_child(doc, nid);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            stk.push_back(c);
        }
    }
    return false;
}

JSValue js_elem_focus(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    GravityNodeId n = (vm != nullptr) ? decode_node_opaque(this_val, vm->element_class_id) : GRAVITY_NODE_INVALID;
    if (vm != nullptr && doc != nullptr && n != GRAVITY_NODE_INVALID) {
        const GravityNodeId sr = gravity_dom_shadow_root(doc, n);
        if (sr != GRAVITY_NODE_INVALID && gravity_dom_shadow_delegates_focus(doc, sr)) {
            std::vector<GravityNodeId> dfs{sr};
            GravityNodeId delegated = GRAVITY_NODE_INVALID;
            while (!dfs.empty()) {
                const GravityNodeId cur = dfs.back();
                dfs.pop_back();
                if (cur != sr && gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) {
                    GravityStrSpan dis{};
                    if (!elem_get_attr_ci(doc, cur, "disabled", &dis)) {
                        const GravityAtom tag = gravity_dom_node_local_name(doc, cur);
                        GravityStrSpan ti{};
                        const bool is_ctrl =
                            (tag == GRAVITY_ATOM_INPUT || tag == GRAVITY_ATOM_TEXTAREA ||
                             tag == GRAVITY_ATOM_SELECT || tag == GRAVITY_ATOM_BUTTON) ||
                            (elem_get_attr_ci(doc, cur, "tabindex", &ti) && ti.length > 0U);
                        if (is_ctrl) {
                            delegated = cur;
                            break;
                        }
                    }
                }
                for (GravityNodeId c = gravity_dom_node_last_child(doc, cur);
                     c != GRAVITY_NODE_INVALID;
                     c = gravity_dom_node_prev_sibling(doc, c)) {
                    dfs.push_back(c);
                }
            }
            if (delegated == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
            n = delegated;
        }
        if (is_node_connected_doc(doc, n) && is_area_element_focusable(doc, n)) {
            const GravityNodeId cur =
                (vm->host.get_focus_node != nullptr) ? vm->host.get_focus_node(vm->host.host_ctx)
                                                     : gravity_dom_focused_node(doc);
            if (cur != n) {
                if (vm->host.set_focus_node != nullptr) vm->host.set_focus_node(n, vm->host.host_ctx);
                else gravity_dom_set_focused_node(doc, n);
            }
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_blur(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId n = (vm != nullptr) ? decode_node_opaque(this_val, vm->element_class_id) : GRAVITY_NODE_INVALID;
    if (vm != nullptr && doc != nullptr && n != GRAVITY_NODE_INVALID) {
        const GravityNodeId cur =
            (vm->host.get_focus_node != nullptr) ? vm->host.get_focus_node(vm->host.host_ctx) : gravity_dom_focused_node(doc);
        if (cur == n) {
            if (vm->host.set_focus_node != nullptr) vm->host.set_focus_node(GRAVITY_NODE_INVALID, vm->host.host_ctx);
            else gravity_dom_set_focused_node(doc, GRAVITY_NODE_INVALID);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_click(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId n = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc != nullptr && n != GRAVITY_NODE_INVALID) {
        bool is_checkbox = false;
        if (gravity_dom_node_local_name(doc, n) == GRAVITY_ATOM_INPUT) {
            GravityStrSpan tsp{};
            is_checkbox = elem_get_attr_ci(doc, n, "type", &tsp) &&
                          gravity_str_eq_ascii_ci(tsp, {"checkbox", 8U});
        }
        GravityStrSpan disp{};
        const bool disabled = elem_get_attr_ci(doc, n, "disabled", &disp);
        if (is_checkbox && !disabled) {
            GravityStrSpan chk{};
            const bool cur = elem_get_attr_ci(doc, n, "checked", &chk);
            if (cur) elem_remove_attr_ci(doc, n, "checked");
            else elem_set_attr_ci(doc, n, "checked", "");
            GravityDomEvent iev{};
            iev.type = "input"; iev.type_len = 5U; iev.bubbles = true; iev.composed = true;
            (void)gravity_dom_dispatch_event(doc, n, &iev);
            GravityDomEvent cev{};
            cev.type = "change"; cev.type_len = 6U; cev.bubbles = true;
            (void)gravity_dom_dispatch_event(doc, n, &cev);
        }
        GravityDomEvent ev{};
        ev.type = "click"; ev.type_len = 5U;
        ev.bubbles = true; ev.cancelable = true; ev.composed = true;
        (void)gravity_dom_dispatch_event(doc, n, &ev);
    }
    return JS_UNDEFINED;
}

GravityStatus register_js_listener(QuickJsVmState* vm,
                                   GravityNodeId target,
                                   const std::string& type,
                                   JSValueConst fn,
                                   bool use_capture,
                                   bool once,
                                   bool passive = false) {
    if (vm == nullptr || target == GRAVITY_NODE_INVALID ||
        (!JS_IsFunction(vm->ctx, fn) && !JS_IsObject(fn)) ||
        vm->listeners.size() >= static_cast<size_t>(GRAVITY_MAX_JS_LISTENERS)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return GRAVITY_ERR_INVALID_STATE;

    vm->listeners.push_back(
        JsListenerEntry{target, type, use_capture, once, passive, false, JS_DupValue(vm->ctx, fn), vm});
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

void parse_listener_opts(JSContext* ctx,
                         int argc,
                         JSValueConst* argv,
                         bool& cap,
                         bool& once,
                         bool& passive,
                         bool& has_passive) {
    cap = false;
    once = false;
    passive = false;
    has_passive = false;
    if (argc < 3) return;
    if (JS_IsObject(argv[2])) {
        JSValue cv = JS_GetPropertyStr(ctx, argv[2], "capture");
        cap = JS_ToBool(ctx, cv) > 0;
        JS_FreeValue(ctx, cv);
        JSValue ov = JS_GetPropertyStr(ctx, argv[2], "once");
        once = JS_ToBool(ctx, ov) > 0;
        JS_FreeValue(ctx, ov);
        JSValue pv = JS_GetPropertyStr(ctx, argv[2], "passive");
        if (!JS_IsUndefined(pv)) {
            has_passive = true;
            passive = JS_ToBool(ctx, pv) > 0;
        }
        JS_FreeValue(ctx, pv);
    } else {
        cap = JS_ToBool(ctx, argv[2]) > 0;
    }
}

bool is_passive_default_event_type(std::string_view t) noexcept {
    return t == "wheel" || t == "mousewheel" || t == "touchstart" || t == "touchmove";
}

bool is_passive_default_dom_target(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    if (node == gravity_document_root(doc) || node == gravity_document_element(doc)) return true;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT &&
        gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML &&
        gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_BODY) {
        return true;
    }
    return false;
}

JSValue js_elem_add_event_listener(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    if (rc) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue fn = JS_GetPropertyStr(ctx, g, "_gravityDetachedAddListener");
        JS_FreeValue(ctx, g);
        if (JS_IsFunction(ctx, fn)) {
            JSValueConst args[3] = {
                argc > 0 ? argv[0] : JS_UNDEFINED,
                argc > 1 ? argv[1] : JS_UNDEFINED,
                argc > 2 ? argv[2] : JS_UNDEFINED};
            JSValue r = JS_Call(ctx, fn, this_val, 3, const_cast<JSValue*>(args));
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, fn);
        return JS_UNDEFINED;
    }
    bool cap = false, once = false, passive = false, has_passive = false;
    parse_listener_opts(ctx, argc, argv, cap, once, passive, has_passive);
    const std::string ev_type = js_to_std_string(ctx, argv[0]);
    if (!has_passive && is_passive_default_event_type(ev_type) &&
        is_passive_default_dom_target(doc, node)) {
        passive = true;
    }
    (void)register_js_listener(vm, node, ev_type, argv[1], cap, once, passive);
    return JS_UNDEFINED;
}

JSValue js_elem_remove_event_listener(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    if (rc) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue fn = JS_GetPropertyStr(ctx, g, "_gravityDetachedRemoveListener");
        JS_FreeValue(ctx, g);
        if (JS_IsFunction(ctx, fn)) {
            JSValueConst args[3] = {
                argc > 0 ? argv[0] : JS_UNDEFINED,
                argc > 1 ? argv[1] : JS_UNDEFINED,
                argc > 2 ? argv[2] : JS_UNDEFINED};
            JSValue r = JS_Call(ctx, fn, this_val, 3, const_cast<JSValue*>(args));
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, fn);
        return JS_UNDEFINED;
    }
    const std::string t = js_to_std_string(ctx, argv[0]);
    bool cap = false, once = false, passive = false, has_passive = false;
    parse_listener_opts(ctx, argc, argv, cap, once, passive, has_passive);
    (void)once; (void)passive; (void)has_passive;
    for (JsListenerEntry& le : vm->listeners) {
        if (!le.removed && le.target == node && le.type == t && le.use_capture == cap &&
            JS_VALUE_GET_PTR(le.fn) == JS_VALUE_GET_PTR(argv[1])) {
            le.removed = true;
            gravity_dom_remove_event_listener(
                doc, node, le.type.data(), le.type.size(), &on_dom_event_to_js, &le, cap);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_dispatch_event(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "dispatchEvent requires Event argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    if (rc) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue fn = JS_GetPropertyStr(ctx, g, "_gravityDetachedDispatch");
        JS_FreeValue(ctx, g);
        JSValue res = JS_TRUE;
        if (JS_IsFunction(ctx, fn)) {
            JSValue a0 = argv[0];
            res = JS_Call(ctx, fn, this_val, 1, &a0);
        }
        JS_FreeValue(ctx, fn);
        return res;
    }

    GravityDomEvent ev{};
    ev.related_target = GRAVITY_NODE_INVALID;
    std::string type_buf;
    uintptr_t detail_key = 0U;
    const bool ev_is_obj = JS_IsObject(argv[0]);
    if (JS_IsString(argv[0])) {
        type_buf = js_to_std_string(ctx, argv[0]);
        ev.bubbles = true;
        ev.cancelable = true;
    } else if (ev_is_obj) {
        JSValue disp_flag = JS_GetPropertyStr(ctx, argv[0], "_dispatching");
        const bool already_dispatching = JS_ToBool(ctx, disp_flag) > 0;
        JS_FreeValue(ctx, disp_flag);
        if (already_dispatching) {
            return throw_dom_exception(ctx, "InvalidStateError", "Event is already being dispatched");
        }
        JSValue init_flag = JS_GetPropertyStr(ctx, argv[0], "_initialized");
        const bool not_init = JS_IsBool(init_flag) && (JS_ToBool(ctx, init_flag) == 0);
        JS_FreeValue(ctx, init_flag);
        if (not_init) {
            return throw_dom_exception(ctx, "InvalidStateError", "Event is not initialized");
        }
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
        JSValue rtv = JS_GetPropertyStr(ctx, argv[0], "relatedTarget");
        GravityDocument* rdoc = nullptr;
        const GravityNodeId rnode = resolve_doc_node(vm, rtv, &rdoc);
        if (rdoc == doc && rnode != GRAVITY_NODE_INVALID) {
            ev.related_target = rnode;
        }
        JS_FreeValue(ctx, rtv);
    } else {
        return JS_ThrowTypeError(ctx, "dispatchEvent argument must be Event");
    }
    ev.type = type_buf.data();
    ev.type_len = type_buf.size();

    JSValue global_obj = JS_GetGlobalObject(ctx);
    if (ev_is_obj) {
        JSValue stv = JS_GetPropertyStr(ctx, argv[0], "_stopped");
        ev.propagation_stopped = JS_ToBool(ctx, stv) > 0;
        JS_FreeValue(ctx, stv);
        JSValue siv = JS_GetPropertyStr(ctx, argv[0], "_stopped_imm");
        ev.stop_immediate_propagation = JS_ToBool(ctx, siv) > 0;
        JS_FreeValue(ctx, siv);
        if (ev.stop_immediate_propagation) ev.propagation_stopped = true;
        JS_SetPropertyStr(ctx, argv[0], "_dispatching", JS_TRUE);
        JS_SetPropertyStr(ctx, argv[0], "target", JS_DupValue(ctx, this_val));
        JS_SetPropertyStr(ctx, argv[0], "srcElement", JS_DupValue(ctx, this_val));
        vm->active_dispatch_events.push_back(JS_DupValue(ctx, argv[0]));
    }

    struct JsWinPhaseCtx {
        QuickJsVmState* vm = nullptr;
        JSContext* ctx = nullptr;
        GravityDocument* doc = nullptr;
        JSValue global_obj = JS_UNDEFINED;
        JSValue ev_obj = JS_UNDEFINED;
        JSValue target_obj = JS_UNDEFINED;
        bool ev_is_obj = false;
    };
    JsWinPhaseCtx wctx{vm, ctx, doc, global_obj, ev_is_obj ? argv[0] : JS_UNDEFINED, this_val, ev_is_obj};
    auto win_phase_cb = [](GravityEventPhase phase, GravityDomEvent* ev_ptr, void* raw_ctx) {
        auto* wc = static_cast<JsWinPhaseCtx*>(raw_ctx);
        if (wc == nullptr || !wc->ev_is_obj || ev_ptr == nullptr) return;
        const GravityNodeId dr = (wc->doc != nullptr) ? gravity_document_root(wc->doc) : GRAVITY_NODE_INVALID;
        JSValue cp_arr = JS_NewArray(wc->ctx);
        uint32_t cpi = 0U;
        if (ev_ptr->composed_path != nullptr && ev_ptr->composed_path_len > 0U) {
            for (size_t i = 0U; i < ev_ptr->composed_path_len; ++i) {
                JSValue cp_node = (dr != GRAVITY_NODE_INVALID && ev_ptr->composed_path[i] == dr)
                                      ? JS_GetPropertyStr(wc->ctx, wc->global_obj, "document")
                                      : make_element_js(wc->ctx, ev_ptr->composed_path[i]);
                JS_SetPropertyUint32(wc->ctx, cp_arr, cpi++, cp_node);
            }
        }
        if (dr != GRAVITY_NODE_INVALID &&
            (ev_ptr->composed_path == nullptr || ev_ptr->composed_path_len == 0U ||
             ev_ptr->composed_path[ev_ptr->composed_path_len - 1U] == dr)) {
            JS_SetPropertyUint32(wc->ctx, cp_arr, cpi++, JS_DupValue(wc->ctx, wc->global_obj));
        }
        JS_SetPropertyStr(wc->ctx, wc->ev_obj, "_composedPathArr", cp_arr);
        JSValue w_tgt = (dr != GRAVITY_NODE_INVALID && ev_ptr->target == dr)
                            ? JS_GetPropertyStr(wc->ctx, wc->global_obj, "document")
                            : (ev_ptr->target != GRAVITY_NODE_INVALID
                                   ? make_element_js(wc->ctx, ev_ptr->target)
                                   : JS_NULL);
        JS_SetPropertyStr(wc->ctx, wc->ev_obj, "target", JS_DupValue(wc->ctx, w_tgt));
        JS_SetPropertyStr(wc->ctx, wc->ev_obj, "srcElement", w_tgt);
        if (ev_ptr->related_target != GRAVITY_NODE_INVALID) {
            JSValue w_rel = (dr != GRAVITY_NODE_INVALID && ev_ptr->related_target == dr)
                                ? JS_GetPropertyStr(wc->ctx, wc->global_obj, "document")
                                : make_element_js(wc->ctx, ev_ptr->related_target);
            JS_SetPropertyStr(wc->ctx, wc->ev_obj, "relatedTarget", w_rel);
        }
        JS_SetPropertyStr(wc->ctx, wc->ev_obj, "_stopped", JS_NewBool(wc->ctx, ev_ptr->propagation_stopped));
        JS_SetPropertyStr(wc->ctx, wc->ev_obj, "_stopped_imm", JS_NewBool(wc->ctx, ev_ptr->stop_immediate_propagation));
        JS_SetPropertyStr(wc->ctx, wc->ev_obj, "_prevented", JS_NewBool(wc->ctx, ev_ptr->default_prevented));

        JSValue wfn = JS_GetPropertyStr(wc->ctx, wc->global_obj, "_gravityDispatchWindow");
        if (JS_IsFunction(wc->ctx, wfn)) {
            JSValueConst wargs[3] = {
                wc->ev_obj, wc->target_obj,
                JS_NewInt32(wc->ctx, phase == GRAVITY_EVENT_CAPTURING ? 1 : 3)};
            JSValue wr = JS_Call(wc->ctx, wfn, wc->global_obj, 3, const_cast<JSValue*>(wargs));
            const bool stopped = (JS_ToBool(wc->ctx, wr) > 0);
            JS_FreeValue(wc->ctx, wr);
            JS_FreeValue(wc->ctx, const_cast<JSValue&>(wargs[2]));
            if (stopped) gravity_dom_event_stop_propagation(ev_ptr);
        }
        JS_FreeValue(wc->ctx, wfn);
        JSValue stv = JS_GetPropertyStr(wc->ctx, wc->ev_obj, "_stopped");
        if (JS_ToBool(wc->ctx, stv) > 0) gravity_dom_event_stop_propagation(ev_ptr);
        JS_FreeValue(wc->ctx, stv);
        JSValue siv = JS_GetPropertyStr(wc->ctx, wc->ev_obj, "_stopped_imm");
        if (JS_ToBool(wc->ctx, siv) > 0) gravity_dom_event_stop_immediate_propagation(ev_ptr);
        JS_FreeValue(wc->ctx, siv);
        JSValue prv = JS_GetPropertyStr(wc->ctx, wc->ev_obj, "_prevented");
        if (JS_ToBool(wc->ctx, prv) > 0) gravity_dom_event_prevent_default(ev_ptr);
        JS_FreeValue(wc->ctx, prv);
    };
    const bool res = (!ev.propagation_stopped)
                         ? gravity_dom_dispatch_event_ex(doc, node, &ev, ev_is_obj ? +win_phase_cb : nullptr, &wctx)
                         : !ev.default_prevented;
    if (ev_is_obj) {
        JS_SetPropertyStr(ctx, argv[0], "currentTarget", JS_NULL);
        JS_SetPropertyStr(ctx, argv[0], "eventPhase", JS_NewInt32(ctx, 0));
        JS_SetPropertyStr(ctx, argv[0], "_dispatching", JS_FALSE);
        JS_SetPropertyStr(ctx, argv[0], "_stopped", JS_FALSE);
        JS_SetPropertyStr(ctx, argv[0], "_stopped_imm", JS_FALSE);
        JS_SetPropertyStr(ctx, argv[0], "_cancelBubble", JS_FALSE);
        JS_FreeValue(ctx, vm->active_dispatch_events.back());
        vm->active_dispatch_events.pop_back();
    }
    JS_FreeValue(ctx, global_obj);
    if (detail_key != 0U) {
        if (auto it = vm->event_details.find(detail_key); it != vm->event_details.end()) {
            JS_FreeValue(ctx, it->second);
            vm->event_details.erase(it);
        }
    }
    if (ev_is_obj) {
        JSValue pv = JS_GetPropertyStr(ctx, argv[0], "defaultPrevented");
        const bool dp = JS_ToBool(ctx, pv) > 0;
        JS_FreeValue(ctx, pv);
        return JS_NewBool(ctx, !dp);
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
static std::string canonicalize_css_prop_str(const std::string& raw) {
    if (raw.empty()) return {};
    char buf[128];
    size_t out_len = 0U;
    if (gravity_css_canonical_property_name(raw.data(), raw.size(), buf, sizeof(buf), &out_len) &&
        out_len < sizeof(buf)) {
        return std::string(buf, out_len);
    }
    std::vector<char> big(out_len + 1U, '\0');
    (void)gravity_css_canonical_property_name(raw.data(), raw.size(), big.data(), big.size(), &out_len);
    return std::string(big.data(), out_len);
}

static std::vector<std::string> split_css_top_level_ws(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0U;
    int depth = 0;
    char q = '\0';
    std::string cur;
    while (i < s.size()) {
        const char ch = s[i];
        if (q != '\0') {
            cur.push_back(ch);
            if (ch == q && (i == 0U || s[i - 1U] != '\\')) q = '\0';
        } else if (ch == '"' || ch == '\'') {
            q = ch;
            cur.push_back(ch);
        } else if (ch == '(' || ch == '[') {
            ++depth;
            cur.push_back(ch);
        } else if ((ch == ')' || ch == ']') && depth > 0) {
            --depth;
            cur.push_back(ch);
        } else if (depth == 0 && std::isspace(static_cast<unsigned char>(ch))) {
            if (!cur.empty()) {
                out.push_back(std::move(cur));
                cur.clear();
            }
        } else {
            cur.push_back(ch);
        }
        ++i;
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

static bool is_css_wide_or_var_inline(const std::string& v) {
    std::string lw;
    lw.reserve(v.size());
    for (char ch : v) lw.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    if (lw == "inherit" || lw == "initial" || lw == "unset" ||
        lw == "revert" || lw == "revert-layer" || lw == "revert-rule") {
        return true;
    }
    return lw.find("var(") != std::string::npos || lw.find("env(") != std::string::npos ||
           lw.find("attr(") != std::string::npos || lw.find("if(") != std::string::npos ||
           lw.find("inherit(") != std::string::npos || lw.find("ident(") != std::string::npos;
}

JSValue js_native_set_inline_style(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, argv[0], &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const std::string raw_prop = js_to_std_string(ctx, argv[1]);
    const std::string prop = canonicalize_css_prop_str(raw_prop);
    const std::string val = js_to_std_string(ctx, argv[2]);
    std::string prio = (argc >= 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3]))
                           ? js_to_std_string(ctx, argv[3])
                           : std::string{};
    for (char& ch : prio) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (prop == "css-text" || prop == "cssText") {
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_STYLE, val.data(), val.size());
        return JS_UNDEFINED;
    }
    std::string validated_val;
    if (!prop.empty() && !val.empty()) {
        std::vector<char> cbuf(std::max<size_t>(val.size() + 64U, 256U), '\0');
        size_t clen = 0U;
        if (!gravity_css_validate_inline_property(prop.data(), prop.size(), val.data(), val.size(),
                                                  cbuf.data(), cbuf.size(), &clen)) {
            return JS_UNDEFINED;
        }
        if (clen >= cbuf.size()) {
            cbuf.resize(clen + 1U, '\0');
            (void)gravity_css_validate_inline_property(prop.data(), prop.size(), val.data(), val.size(),
                                                       cbuf.data(), cbuf.size(), &clen);
        }
        validated_val.assign(cbuf.data(), clen);
    }

    std::vector<std::pair<std::string, std::string>> to_emit;
    std::vector<std::string> drop_props;
    drop_props.push_back(prop);
    if (prop == "flex") {
        drop_props.push_back("flex-grow");
        drop_props.push_back("flex-shrink");
        drop_props.push_back("flex-basis");
        if (!validated_val.empty() && !is_css_wide_or_var_inline(validated_val)) {
            const auto parts = split_css_top_level_ws(validated_val);
            if (parts.size() == 3U) {
                to_emit.emplace_back("flex-grow", parts[0]);
                to_emit.emplace_back("flex-shrink", parts[1]);
                to_emit.emplace_back("flex-basis", parts[2]);
            }
        }
    } else if (prop == "flex-flow") {
        drop_props.push_back("flex-direction");
        drop_props.push_back("flex-wrap");
        if (!validated_val.empty() && !is_css_wide_or_var_inline(validated_val)) {
            const auto parts = split_css_top_level_ws(validated_val);
            std::string dir = "row";
            bool has_wrap_rev = false;
            bool has_wrap = false;
            bool has_balance = false;
            for (const std::string& p : parts) {
                if (p == "row" || p == "row-reverse" || p == "column" || p == "column-reverse") {
                    dir = p;
                } else if (p == "wrap-reverse") {
                    has_wrap_rev = true;
                } else if (p == "wrap") {
                    has_wrap = true;
                } else if (p == "balance") {
                    has_balance = true;
                }
            }
            std::string wrap = "nowrap";
            if (has_wrap_rev && has_balance) wrap = "wrap-reverse balance";
            else if (has_balance) wrap = "balance";
            else if (has_wrap_rev) wrap = "wrap-reverse";
            else if (has_wrap) wrap = "wrap";
            to_emit.emplace_back("flex-direction", dir);
            to_emit.emplace_back("flex-wrap", wrap);
        }
    } else if (prop == "flex-grow" || prop == "flex-shrink" || prop == "flex-basis") {
        drop_props.push_back("flex");
    } else if (prop == "flex-direction" || prop == "flex-wrap") {
        drop_props.push_back("flex-flow");
    } else if (prop == "animation") {
        drop_props.push_back("animation-delay");
        drop_props.push_back("animation-direction");
        drop_props.push_back("animation-duration");
        drop_props.push_back("animation-fill-mode");
        drop_props.push_back("animation-iteration-count");
        drop_props.push_back("animation-name");
        drop_props.push_back("animation-play-state");
        drop_props.push_back("animation-range-end");
        drop_props.push_back("animation-range-start");
        drop_props.push_back("animation-timeline");
        drop_props.push_back("animation-timing-function");
        if (!validated_val.empty() && is_css_wide_or_var_inline(validated_val)) {
            to_emit.emplace_back("animation", validated_val);
        }
    } else if (prop.starts_with("animation-")) {
        drop_props.push_back("animation");
    } else if (prop == "grid-area") {
        drop_props.push_back("grid-row-start");
        drop_props.push_back("grid-column-start");
        drop_props.push_back("grid-row-end");
        drop_props.push_back("grid-column-end");
        drop_props.push_back("grid-row");
        drop_props.push_back("grid-column");
        if (!validated_val.empty() && !is_css_wide_or_var_inline(validated_val)) {
            auto trim_slice = [](std::string_view sv) -> std::string {
                while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1U);
                while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1U);
                return std::string(sv);
            };
            std::vector<std::string> parts;
            size_t seg_start = 0U;
            int paren_d = 0;
            const std::string_view val_sv(validated_val);
            for (size_t i = 0U; i < val_sv.size(); ++i) {
                const char c = val_sv[i];
                if (c == '(' || c == '[') ++paren_d;
                else if ((c == ')' || c == ']') && paren_d > 0) --paren_d;
                else if (c == '/' && paren_d == 0) {
                    parts.push_back(trim_slice(val_sv.substr(seg_start, i - seg_start)));
                    seg_start = i + 1U;
                }
            }
            parts.push_back(trim_slice(val_sv.substr(seg_start)));
            auto is_grid_ident = [](const std::string& s) -> bool {
                if (s.empty() || s == "auto") return false;
                /* Unescape CSS hex/char escapes (e.g. `\31 st`) before ident validity checks. */
                std::string u;
                u.reserve(s.size());
                for (size_t i = 0U; i < s.size(); ++i) {
                    if (s[i] == '\\' && i + 1U < s.size()) {
                        ++i;
                        size_t hex_cnt = 0U;
                        while (i < s.size() && hex_cnt < 6U &&
                               std::isxdigit(static_cast<unsigned char>(s[i]))) {
                            ++i;
                            ++hex_cnt;
                        }
                        if (hex_cnt > 0U) {
                            if (i < s.size() && s[i] == ' ') ++i;
                            --i;
                        }
                        u.push_back('x');
                        continue;
                    }
                    u.push_back(s[i]);
                }
                const char c0 = u[0];
                if (c0 == '+' || c0 == '-' || c0 == '.' ||
                    std::isdigit(static_cast<unsigned char>(c0))) {
                    if (c0 != '-' || u.size() == 1U ||
                        std::isdigit(static_cast<unsigned char>(u[1])) || u[1] == '.') {
                        return false;
                    }
                }
                if (u == "span" || u.rfind("span ", 0U) == 0U) return false;
                for (char ch : u) {
                    if (std::isspace(static_cast<unsigned char>(ch)) || ch == '(') return false;
                }
                return true;
            };
            const std::string& rs = parts[0];
            const std::string cs =
                (parts.size() > 1U) ? parts[1] : (is_grid_ident(rs) ? rs : std::string("auto"));
            const std::string re =
                (parts.size() > 2U) ? parts[2] : (is_grid_ident(rs) ? rs : std::string("auto"));
            const std::string ce =
                (parts.size() > 3U) ? parts[3] : (is_grid_ident(cs) ? cs : std::string("auto"));
            to_emit.emplace_back("grid-row-start", rs);
            to_emit.emplace_back("grid-column-start", cs);
            to_emit.emplace_back("grid-row-end", re);
            to_emit.emplace_back("grid-column-end", ce);
        }
    }

    if (to_emit.empty() && !prop.empty() && !validated_val.empty()) {
        to_emit.emplace_back(prop, validated_val);
    }

    GravityStrSpan cur{};
    std::string style_str;
    if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &cur) &&
        cur.data != nullptr && cur.length > 0U) {
        const std::string_view existing(cur.data, cur.length);
        size_t pos = 0U;
        while (pos < existing.size()) {
            size_t semi = existing.find(';', pos);
            if (semi == std::string_view::npos) semi = existing.size();
            std::string_view decl = existing.substr(pos, semi - pos);
            const size_t col = decl.find(':');
            bool drop = false;
            if (col != std::string_view::npos) {
                std::string_view k = decl.substr(0U, col);
                while (!k.empty() && std::isspace(static_cast<unsigned char>(k.front()))) k.remove_prefix(1U);
                while (!k.empty() && std::isspace(static_cast<unsigned char>(k.back()))) k.remove_suffix(1U);
                const std::string kc = canonicalize_css_prop_str(std::string(k));
                for (const std::string& dp : drop_props) {
                    if (kc == dp) {
                        drop = true;
                        break;
                    }
                }
            }
            if (!drop) {
                while (!decl.empty() && std::isspace(static_cast<unsigned char>(decl.front()))) decl.remove_prefix(1U);
                if (!decl.empty()) {
                    if (!style_str.empty()) style_str.push_back(' ');
                    style_str.append(decl);
                    style_str.push_back(';');
                }
            }
            pos = semi + 1U;
        }
    }
    for (const auto& [ep_name, ep_val] : to_emit) {
        if (!style_str.empty()) style_str.push_back(' ');
        style_str.append(ep_name);
        style_str.append(": ");
        style_str.append(ep_val);
        if (prio == "important") style_str.append(" !important");
        style_str.push_back(';');
    }
    gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                 GRAVITY_ATOM_ATTR_STYLE, style_str.data(), style_str.size());
    return JS_UNDEFINED;
}

JSValue js_native_css_supports_prop(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_FALSE;
    const std::string p = js_to_std_string(ctx, argv[0]);
    const std::string v = js_to_std_string(ctx, argv[1]);
    return JS_NewBool(ctx, gravity_css_supports_property_value(p.data(), p.size(), v.data(), v.size()));
}

JSValue js_native_css_has_prop(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    const std::string p = js_to_std_string(ctx, argv[0]);
    return JS_NewBool(ctx, gravity_css_is_supported_property(p.data(), p.size()));
}

JSValue js_native_css_supports_cond(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    const std::string c = js_to_std_string(ctx, argv[0]);
    return JS_NewBool(ctx, gravity_css_supports_condition(c.data(), c.size()));
}

JSValue js_native_canonicalize_selector(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    const std::string s = js_to_std_string(ctx, argv[0]);
    const bool allow_relative = (argc >= 2 && JS_ToBool(ctx, argv[1]) > 0);
    std::vector<char> buf(std::max<size_t>(s.size() * 2U + 64U, 256U), '\0');
    size_t out_len = 0U;
    GravityStatus st = gravity_css_canonicalize_selector_ex(
        s.data(), s.size(), allow_relative, buf.data(), buf.size(), &out_len);
    if (st == GRAVITY_ERR_OVERFLOW && out_len < kComputedStyleBufSize) {
        buf.resize(out_len + 1U, '\0');
        st = gravity_css_canonicalize_selector_ex(
            s.data(), s.size(), allow_relative, buf.data(), buf.size(), &out_len);
    }
    if (st != GRAVITY_OK) return JS_NULL;
    return JS_NewStringLen(ctx, buf.data(), out_len);
}

JSValue js_elem_set_html_unsafe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return js_elem_set_inner_html(ctx, this_val, argc, argv);
}

/* ======================== Document, Window, Timers, URL, Text, Storage ======================== */

JSValue js_doc_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_UNDEFINED;
    std::string combined;
    for (int i = 0; i < argc; ++i) combined.append(js_to_std_string(ctx, argv[i]));
    if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(this_val, vm->detached_doc_class_id))) {
        if (dw->iframe_node != GRAVITY_NODE_INVALID && vm->host.iframe_doc_write != nullptr) {
            (void)vm->host.iframe_doc_write(dw->iframe_node, combined.data(), combined.size(), vm->host.host_ctx);
        }
        return JS_UNDEFINED;
    }
    if (vm->host.document_write != nullptr) {
        (void)vm->host.document_write(combined.data(), combined.size(), vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_doc_open(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_UNDEFINED;
    if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(this_val, vm->detached_doc_class_id))) {
        if (dw->iframe_node != GRAVITY_NODE_INVALID && vm->host.iframe_doc_open != nullptr) {
            (void)vm->host.iframe_doc_open(dw->iframe_node, vm->host.host_ctx);
        }
        return JS_DupValue(ctx, this_val);
    }
    if (vm->host.document_open != nullptr) (void)vm->host.document_open(vm->host.host_ctx);
    return JS_DupValue(ctx, this_val);
}

JSValue js_doc_close(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_UNDEFINED;
    if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(this_val, vm->detached_doc_class_id))) {
        if (dw->iframe_node != GRAVITY_NODE_INVALID && vm->host.iframe_doc_close != nullptr) {
            (void)vm->host.iframe_doc_close(dw->iframe_node, vm->host.host_ctx);
            if (vm->host.get_iframe_document != nullptr && dw->rc != nullptr) {
                GravityDocument* next_doc =
                    vm->host.get_iframe_document(dw->iframe_node, vm->host.host_ctx);
                if (next_doc != dw->rc->doc) {
                    dw->rc->doc = next_doc;
                    dw->rc->cache_id = ++vm->next_doc_cache_id;
                }
            }
        }
        return JS_UNDEFINED;
    }
    if (vm->host.document_close != nullptr) (void)vm->host.document_close(vm->host.host_ctx);
    return JS_UNDEFINED;
}

JSValue js_doc_query_selector(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    const std::string sel = js_to_std_string(ctx, argv[0]);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    GravityNodeId found = GRAVITY_NODE_INVALID;
    if (!rc && vm->host.query_selector != nullptr) {
        found = vm->host.query_selector(sel.data(), sel.size(), vm->host.host_ctx);
    }
    if (found == GRAVITY_NODE_INVALID) {
        GravityCssSelectorList* list = nullptr;
        if (gravity_css_parse_selector(sel.data(), sel.size(), nullptr, &list) != GRAVITY_OK ||
            list == nullptr) {
            return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
        }
        found = gravity_css_query_selector(list, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(list);
    }
    return make_doc_node_js(ctx, doc, rc, found);
}

JSValue js_doc_query_selector_all(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    return query_all_to_js_array(ctx, doc, rc, GRAVITY_NODE_INVALID, js_to_std_string(ctx, argv[0]));
}

JSValue js_doc_get_element_by_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string target_id = js_to_std_string(ctx, argv[0]);
    if (target_id.empty()) return JS_NULL;
    const GravityNodeId doc_root = gravity_document_root(doc);
    std::vector<GravityNodeId> stk{doc_root};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (nid != doc_root && gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_tree_root(doc, nid) == doc_root) {
            GravityStrSpan idsp{};
            if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                std::string_view(idsp.data, idsp.length) == target_id) {
                return make_doc_node_js(ctx, doc, rc, nid);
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

JSValue js_doc_create_element(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "createElement requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string tag = js_to_std_string(ctx, argv[0]);
    if (!is_valid_dom_elem_local_name(tag)) {
        return throw_dom_exception(ctx, "InvalidCharacterError", "Invalid element localName");
    }
    const bool is_xml = (rc != nullptr && rc->is_xml) || is_detached_doc_xml(vm, doc);
    const bool use_html_ns = (rc == nullptr)
                                 ? !is_xml
                                 : (rc->content_type == "text/html" ||
                                    rc->content_type == "application/xhtml+xml");
    const GravityNamespace el_ns = use_html_ns ? GRAVITY_NS_HTML : GRAVITY_NS_NONE;
    const GravityAtom a = is_xml
                              ? gravity_atom_intern(gravity_document_atoms(doc), tag.data(), tag.size())
                              : gravity_atom_intern_ascii_lower(gravity_document_atoms(doc), tag.data(), tag.size());
    const GravityNodeId el = gravity_dom_create_element(doc, el_ns, a);
    if (el != GRAVITY_NODE_INVALID && vm != nullptr) {
        vm->node_creation_realm_id[doc_node_key(doc, el)] = doc_realm_id(vm, doc);
    }
    if (!is_xml && a == GRAVITY_ATOM_TEMPLATE && el != GRAVITY_NODE_INVALID) {
        (void)gravity_dom_set_template_content(doc, el, gravity_dom_create_fragment(doc));
    }
    if (el_ns == GRAVITY_NS_HTML) upgrade_node_if_custom(vm, doc, el);
    return make_doc_node_js(ctx, doc, rc, el);
}

JSValue js_doc_create_pi(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "createProcessingInstruction requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string tgt = js_to_std_string(ctx, argv[0]);
    const std::string dat = js_to_std_string(ctx, argv[1]);
    if (!is_xml_name_utf8(tgt) || dat.find("?>") != std::string::npos) {
        return throw_dom_exception(ctx, "InvalidCharacterError", "Invalid ProcessingInstruction target or data");
    }
    return make_doc_node_js(
        ctx, doc, rc, gravity_dom_create_pi(doc, tgt.data(), tgt.size(), dat.data(), dat.size()));
}

JSValue js_doc_create_cdata_section(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "createCDATASection requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    if (!rc || (!rc->is_xml && !is_detached_doc_xml(vm, doc))) {
        return throw_dom_exception(ctx, "NotSupportedError", "CDATASection is only supported in XML documents");
    }
    const std::string dat = js_to_std_string(ctx, argv[0]);
    if (dat.find("]]>") != std::string::npos) {
        return throw_dom_exception(ctx, "InvalidCharacterError", "CDATA section cannot contain ]]>");
    }
    const GravityNodeId n = gravity_dom_create_text(doc, dat.data(), dat.size());
    if (n != GRAVITY_NODE_INVALID && vm != nullptr) {
        vm->cdata_nodes.insert(doc_node_key(doc, n));
    }
    return make_doc_node_js(ctx, doc, rc, n);
}

JSValue js_doc_import_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "importNode requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> dst_rc;
    GravityDocument* dst_doc = resolve_this_doc(vm, this_val, &dst_rc);
    if (dst_doc == nullptr) return JS_NULL;
    if (is_attr_wrapper_js(ctx, argv[0])) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue attr_ctor = JS_GetPropertyStr(ctx, g, "Attr");
        JSValue nmv = JS_GetPropertyStr(ctx, argv[0], "name");
        JSValue valv = JS_GetPropertyStr(ctx, argv[0], "value");
        JSValue lnv = JS_GetPropertyStr(ctx, argv[0], "localName");
        JSValue nsv = JS_GetPropertyStr(ctx, argv[0], "namespaceURI");
        JSValue pfxv = JS_GetPropertyStr(ctx, argv[0], "prefix");
        JSValueConst cargs[2] = {nmv, valv};
        JSValue copy = JS_CallConstructor(ctx, attr_ctor, 2, const_cast<JSValue*>(cargs));
        JS_FreeValue(ctx, nmv); JS_FreeValue(ctx, valv); JS_FreeValue(ctx, attr_ctor); JS_FreeValue(ctx, g);
        JS_SetPropertyStr(ctx, copy, "localName", lnv);
        JS_SetPropertyStr(ctx, copy, "namespaceURI", nsv);
        JS_SetPropertyStr(ctx, copy, "prefix", pfxv);
        JS_SetPropertyStr(ctx, copy, "ownerElement", JS_NULL);
        JS_SetPropertyStr(ctx, copy, "ownerDocument", JS_DupValue(ctx, this_val));
        return copy;
    }
    GravityDocument* src_doc = nullptr;
    const GravityNodeId src_node = resolve_doc_node(vm, argv[0], &src_doc);
    if (src_doc == nullptr || src_node == GRAVITY_NODE_INVALID ||
        src_node == gravity_document_root(src_doc)) {
        return throw_dom_exception(ctx, "NotSupportedError", "Cannot import Document node");
    }
    const bool deep = (argc >= 2) && (JS_ToBool(ctx, argv[1]) > 0);
    const GravityNodeId cpy = clone_subtree_into(vm, src_doc, src_node, dst_doc, deep);
    return make_doc_node_js(ctx, dst_doc, dst_rc, cpy);
}

JSValue js_doc_adopt_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "adoptNode requires 1 argument");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> dst_rc;
    GravityDocument* dst_doc = resolve_this_doc(vm, this_val, &dst_rc);
    if (is_attr_wrapper_js(ctx, argv[0])) {
        JSValue owner_el = JS_GetPropertyStr(ctx, argv[0], "ownerElement");
        if (JS_IsObject(owner_el)) {
            JSValue rem = js_elem_remove_attribute_node(ctx, owner_el, 1, argv);
            if (JS_IsException(rem)) { JS_FreeValue(ctx, owner_el); return rem; }
            JS_FreeValue(ctx, rem);
        }
        JS_FreeValue(ctx, owner_el);
        JS_SetPropertyStr(ctx, argv[0], "_ownerDoc", JS_DupValue(ctx, this_val));
        return JS_DupValue(ctx, argv[0]);
    }
    GravityDocument* src_doc = nullptr;
    std::shared_ptr<DetachedDocRc> src_rc;
    const GravityNodeId src_node = resolve_doc_node(vm, argv[0], &src_doc, &src_rc);
    if (dst_doc == nullptr || src_doc == nullptr || src_node == GRAVITY_NODE_INVALID ||
        src_node == gravity_document_root(src_doc)) {
        return throw_dom_exception(ctx, "NotSupportedError", "Cannot adopt Document node");
    }
    if (src_doc == dst_doc) {
        (void)gravity_dom_remove_child(src_doc, src_node);
        return JS_DupValue(ctx, argv[0]);
    }
    GravityNodeId adopted = GRAVITY_NODE_INVALID;
    if (!adopt_node_across_docs(vm, ctx, argv[0], src_doc, src_rc, src_node, dst_doc, dst_rc, &adopted)) {
        return JS_NULL;
    }
    return make_doc_node_js(ctx, dst_doc, dst_rc, adopted);
}

bool validate_qname_and_ns(JSContext* ctx,
                           std::string_view ns_str,
                           std::string_view qname,
                           std::string* out_pfx,
                           std::string* out_local,
                           JSValue* out_err,
                           bool is_attr) {
    if (qname.empty()) {
        *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Empty qualifiedName");
        return false;
    }
    const size_t colon = qname.find(':');
    std::string pfx;
    std::string local;
    if (colon != std::string_view::npos) {
        pfx = std::string(qname.substr(0U, colon));
        local = std::string(qname.substr(colon + 1U));
        if (!is_valid_dom_ns_prefix(pfx) ||
            !(is_attr ? is_valid_dom_attr_local_name(local) : is_valid_dom_elem_local_name(local))) {
            *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Invalid XML QName");
            return false;
        }
    } else {
        local = std::string(qname);
        if (!(is_attr ? is_valid_dom_attr_local_name(local) : is_valid_dom_elem_local_name(local))) {
            *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Invalid XML Name");
            return false;
        }
    }
    if (!pfx.empty() && ns_str.empty()) {
        *out_err = throw_dom_exception(ctx, "NamespaceError", "Prefix requires non-null namespace");
        return false;
    }
    if (pfx == "xml" && ns_str != "http://www.w3.org/XML/1998/namespace") {
        *out_err = throw_dom_exception(ctx, "NamespaceError", "xml prefix requires XML namespace");
        return false;
    }
    if ((qname == "xmlns" || pfx == "xmlns") && ns_str != "http://www.w3.org/2000/xmlns/") {
        *out_err = throw_dom_exception(ctx, "NamespaceError", "xmlns requires XMLNS namespace");
        return false;
    }
    if (ns_str == "http://www.w3.org/2000/xmlns/" && qname != "xmlns" && pfx != "xmlns") {
        *out_err = throw_dom_exception(ctx, "NamespaceError", "XMLNS namespace requires xmlns name or prefix");
        return false;
    }
    *out_pfx = std::move(pfx);
    *out_local = std::move(local);
    return true;
}

JSValue js_doc_create_element_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "createElementNS requires 2 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const GravityNamespace ns = parse_ns_uri_vm(vm, ctx, argv[0]);
    const std::string ns_str = (JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) ? std::string{} : js_to_std_string(ctx, argv[0]);
    const std::string qname = js_to_std_string(ctx, argv[1]);
    std::string pfx;
    std::string local;
    JSValue qerr = JS_UNDEFINED;
    if (!validate_qname_and_ns(ctx, ns_str, qname, &pfx, &local, &qerr)) {
        return qerr;
    }
    const GravityAtom a = gravity_atom_intern(gravity_document_atoms(doc), local.data(), local.size());
    const GravityNodeId el = gravity_dom_create_element(doc, ns, a);
    if (el != GRAVITY_NODE_INVALID && vm != nullptr) {
        const DetachedNodeKey dk = doc_node_key(doc, el);
        vm->node_creation_realm_id[dk] = doc_realm_id(vm, doc);
        if (!pfx.empty()) vm->elem_prefixes.emplace(dk, pfx);
    }
    if (ns == GRAVITY_NS_HTML && a == GRAVITY_ATOM_TEMPLATE && el != GRAVITY_NODE_INVALID) {
        (void)gravity_dom_set_template_content(doc, el, gravity_dom_create_fragment(doc));
    }
    if (ns == GRAVITY_NS_HTML) upgrade_node_if_custom(vm, doc, el);
    return make_doc_node_js(ctx, doc, rc, el);
}

/* ---------- CustomElementRegistry & DOMParser / XMLSerializer ---------- */
static std::shared_ptr<DetachedDocRc> find_rc_for_doc(QuickJsVmState* vm, const GravityDocument* doc) {
    if (vm == nullptr || doc == nullptr || doc == get_host_doc(vm)) return {};
    for (const auto& ikv : vm->iframe_doc_wrappers) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(
                JS_GetOpaque(ikv.second, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr && dw->rc->doc == doc) return dw->rc;
        }
    }
    for (const auto& dkv : vm->detached_doc_wrappers) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(
                JS_GetOpaque(dkv.second, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr && dw->rc->doc == doc) return dw->rc;
        }
    }
    return {};
}

static GravityDocument* find_doc_for_realm(QuickJsVmState* vm, uint64_t rid) {
    if (vm == nullptr) return nullptr;
    if (rid == 0ULL) return get_host_doc(vm);
    for (const auto& kv : vm->doc_default_realm_id) {
        if (kv.second == rid) return const_cast<GravityDocument*>(kv.first);
    }
    return nullptr;
}

static void upgrade_subtree_custom(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId root) {
    if (vm == nullptr || doc == nullptr || root == GRAVITY_NODE_INVALID) return;
    std::vector<GravityNodeId> stk{root};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            upgrade_node_if_custom(vm, doc, nid);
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

static JSValue ce_define_in_doc(QuickJsVmState* vm,
                                JSContext* ctx,
                                GravityDocument* target_doc,
                                uint64_t reg_id,
                                int argc,
                                JSValueConst* argv) {
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
        return JS_ThrowTypeError(ctx, "customElements.define(name, ctor) requires function ctor");
    }
    if (vm == nullptr) return JS_UNDEFINED;
    std::string name = js_to_std_string(ctx, argv[0]);
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (!is_valid_custom_element_name(name)) {
        return JS_ThrowSyntaxError(ctx, "Invalid custom element name");
    }
    auto& reg = custom_registry_for_realm(vm, reg_id);
    if (auto it = reg.find(name); it != reg.end() && !JS_IsUndefined(it->second.ctor)) {
        return throw_dom_exception(ctx, "NotSupportedError", "custom element already defined");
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

    auto existing = std::move(reg[name]);
    def.when_defined_resolvers = std::move(existing.when_defined_resolvers);
    reg[name] = std::move(def);

    if (target_doc != nullptr) {
        const size_t n = gravity_document_node_count(target_doc);
        for (size_t i = 1U; i <= n; ++i) {
            const GravityNodeId nid = static_cast<GravityNodeId>(i);
            if (gravity_dom_node_kind(target_doc, nid) != GRAVITY_NODE_ELEMENT) continue;
            const GravityStrSpan sp = gravity_dom_node_tag_name(target_doc, nid);
            if (sp.data == nullptr) continue;
            std::string tl(sp.data, sp.length);
            for (char& ch : tl) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (tl == name && is_node_connected_doc(target_doc, nid)) {
                upgrade_node_if_custom(vm, target_doc, nid);
                (void)invoke_custom_reaction_ex(vm, target_doc, nid, "connectedCallback", 0, nullptr);
            }
        }
    }

    auto& stored = reg[name];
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

static JSValue ce_get_in_doc(QuickJsVmState* vm, JSContext* ctx, uint64_t reg_id,
                             int argc, JSValueConst* argv) {
    if (argc < 1 || vm == nullptr) return JS_UNDEFINED;
    std::string name = js_to_std_string(ctx, argv[0]);
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const auto& reg = custom_registry_for_realm(vm, reg_id);
    auto it = reg.find(name);
    if (it == reg.end() || JS_IsUndefined(it->second.ctor)) return JS_UNDEFINED;
    return JS_DupValue(ctx, it->second.ctor);
}

static JSValue ce_when_defined_in_doc(QuickJsVmState* vm, JSContext* ctx, uint64_t reg_id,
                                      int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "whenDefined requires name");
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
    auto& reg = custom_registry_for_realm(vm, reg_id);
    auto it = reg.find(name);
    if (it != reg.end() && !JS_IsUndefined(it->second.ctor)) {
        JSValue arg = JS_DupValue(ctx, it->second.ctor);
        JSValue r = JS_Call(ctx, resolvers[0], JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, resolvers[0]);
    } else {
        reg[name].when_defined_resolvers.push_back(resolvers[0]);
    }
    JS_FreeValue(ctx, resolvers[1]);
    return p;
}

JSValue js_custom_elements_define(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    return ce_define_in_doc(vm, ctx, get_host_doc(vm), 0ULL, argc, argv);
}

JSValue js_custom_elements_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    return ce_get_in_doc(vm_from_ctx(ctx), ctx, 0ULL, argc, argv);
}

JSValue js_custom_elements_when_defined(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    return ce_when_defined_in_doc(vm_from_ctx(ctx), ctx, 0ULL, argc, argv);
}

JSValue js_custom_elements_upgrade(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "customElements.upgrade requires a Node");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId root = resolve_doc_node(vm, argv[0], &doc);
    if (doc != nullptr && root != GRAVITY_NODE_INVALID && doc_realm_id(vm, doc) == 0ULL) {
        upgrade_subtree_custom(vm, doc, root);
    }
    return JS_UNDEFINED;
}

JSValue js_custom_el_alloc_for_tag(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    JSValue ctor = argv[0];
    std::string matched_tag;
    uint64_t matched_rid = 0ULL;
    bool found = false;
    for (const auto& [tag_nm, def] : vm->custom_elements) {
        if (JS_VALUE_GET_PTR(def.ctor) == JS_VALUE_GET_PTR(ctor)) {
            matched_tag = tag_nm;
            matched_rid = 0ULL;
            found = true;
            break;
        }
    }
    if (!found) {
        for (const auto& [rid, reg] : vm->scoped_custom_elements) {
            for (const auto& [tag_nm, def] : reg) {
                if (JS_VALUE_GET_PTR(def.ctor) == JS_VALUE_GET_PTR(ctor)) {
                    matched_tag = tag_nm;
                    matched_rid = rid;
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
    }
    GravityDocument* doc = found ? find_doc_for_realm(vm, matched_rid) : nullptr;
    if (!found || doc == nullptr) return JS_NULL;
    const GravityAtom a = gravity_atom_intern_ascii_lower(
        gravity_document_atoms(doc), matched_tag.data(), matched_tag.size());
    const GravityNodeId el = gravity_dom_create_element(doc, GRAVITY_NS_HTML, a);
    if (el == GRAVITY_NODE_INVALID) return JS_NULL;
    vm->node_creation_realm_id[doc_node_key(doc, el)] = matched_rid;
    gravity_dom_set_custom_defined(doc, el, true);
    vm->upgraded_custom_nodes.insert(
        DetachedNodeKey{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc)), el});
    std::shared_ptr<DetachedDocRc> rc = find_rc_for_doc(vm, doc);
    JSValue raw = make_doc_node_js(ctx, doc, rc, el);
    if (JS_IsException(raw)) return raw;
    JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
    if (JS_IsObject(proto)) (void)JS_SetPrototype(ctx, raw, proto);
    JS_FreeValue(ctx, proto);
    return raw;
}

void detached_doc_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetAnyOpaque(val, &cid));
    if (dw != nullptr && dw->vm != nullptr && dw->rc != nullptr && dw->rc->doc != nullptr) {
        dw->vm->xml_docs.erase(dw->rc->doc);
    }
    delete dw;
}

void detached_elem_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    delete static_cast<JsDetachedElemWrap*>(JS_GetAnyOpaque(val, &cid));
}

JSValue wrap_new_detached_doc(JSContext* ctx,
                              QuickJsVmState* vm,
                              GravityDocument* doc,
                              bool is_xml,
                              std::string content_type) {
    if (doc == nullptr || vm == nullptr) return JS_NULL;
    auto rc = std::make_shared<DetachedDocRc>();
    rc->doc = doc;
    rc->owns = true;
    rc->is_xml = is_xml;
    rc->content_type = std::move(content_type);
    rc->cache_id = ++vm->next_doc_cache_id;
    if (is_xml) vm->xml_docs.insert(doc);
    JSValue d = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
    if (!JS_IsException(d)) {
        JS_SetOpaque(d, new JsDetachedDocWrap{vm, std::move(rc), GRAVITY_NODE_INVALID});
        vm->detached_doc_wrappers.emplace(vm->next_doc_cache_id, JS_DupValue(ctx, d));
    }
    return d;
}

JSValue js_native_new_document(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const bool is_xml = (argc >= 1) ? (JS_ToBool(ctx, argv[0]) > 0) : true;
    const std::string ct = (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]))
                               ? js_to_std_string(ctx, argv[1])
                               : (is_xml ? std::string("application/xml") : std::string("text/html"));
    GravityDocument* doc = gravity_document_create(
        vm != nullptr && vm->adapter != nullptr ? vm->adapter->allocator : nullptr, 0U);
    if (doc == nullptr) return JS_NULL;
    return wrap_new_detached_doc(ctx, vm, doc, is_xml, ct);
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
        if (mime == "text/html") {
            GravityDocument* parsed = nullptr;
            if (gravity_html_parse_utf8(src.data(), src.size(), nullptr, &parsed) != GRAVITY_OK ||
                parsed == nullptr) {
                return JS_NULL;
            }
            return wrap_new_detached_doc(c, vm, parsed, false, mime);
        }
        GravityDocument* xdoc = nullptr;
        std::vector<GravityNodeId> cdatas;
        auto rec_cd = [](GravityNodeId nid, void* raw) {
            if (auto* v = static_cast<std::vector<GravityNodeId>*>(raw)) v->push_back(nid);
        };
        if (gravity_xml_parse_utf8(
                src.data(), src.size(), mime.data(), mime.size(),
                vm != nullptr && vm->adapter != nullptr ? vm->adapter->allocator : nullptr,
                rec_cd, &cdatas, &xdoc) != GRAVITY_OK ||
            xdoc == nullptr) {
            return JS_NULL;
        }
        if (vm != nullptr) {
            for (const GravityNodeId cn : cdatas) vm->cdata_nodes.insert(doc_node_key(xdoc, cn));
        }
        return wrap_new_detached_doc(c, vm, xdoc, true, mime);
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
        const GravityNodeId node = resolve_doc_node(vm, argv[0], &doc);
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

JSValue js_doc_create_text_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string s = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    const GravityNodeId tn = gravity_dom_create_text(doc, s.data(), s.size());
    if (tn != GRAVITY_NODE_INVALID && vm != nullptr) {
        vm->node_creation_realm_id[doc_node_key(doc, tn)] = doc_realm_id(vm, doc);
    }
    return make_doc_node_js(ctx, doc, rc, tn);
}

JSValue js_doc_create_comment(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string s = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    const GravityNodeId cn = gravity_dom_create_comment(doc, s.data(), s.size());
    if (cn != GRAVITY_NODE_INVALID && vm != nullptr) {
        vm->node_creation_realm_id[doc_node_key(doc, cn)] = doc_realm_id(vm, doc);
    }
    return make_doc_node_js(ctx, doc, rc, cn);
}

JSValue js_doc_create_fragment(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    return doc != nullptr ? make_doc_node_js(ctx, doc, rc, gravity_dom_create_fragment(doc)) : JS_NULL;
}

JSValue js_doc_add_event_listener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_UNDEFINED;
    bool cap = false, once = false, passive = false, has_passive = false;
    parse_listener_opts(ctx, argc, argv, cap, once, passive, has_passive);
    const std::string ev_type = js_to_std_string(ctx, argv[0]);
    if (!has_passive && is_passive_default_event_type(ev_type)) {
        passive = true;
    }
    (void)register_js_listener(vm, gravity_document_root(doc), ev_type, argv[1], cap, once, passive);
    return JS_UNDEFINED;
}

JSValue js_doc_remove_event_listener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_UNDEFINED;
    const GravityNodeId root = gravity_document_root(doc);
    const std::string t = js_to_std_string(ctx, argv[0]);
    bool cap = false, once = false, passive = false, has_passive = false;
    parse_listener_opts(ctx, argc, argv, cap, once, passive, has_passive);
    (void)once; (void)passive; (void)has_passive;
    for (JsListenerEntry& le : vm->listeners) {
        if (!le.removed && le.target == root && le.type == t && le.use_capture == cap &&
            JS_VALUE_GET_PTR(le.fn) == JS_VALUE_GET_PTR(argv[1])) {
            le.removed = true;
            gravity_dom_remove_event_listener(
                doc, root, le.type.data(), le.type.size(), &on_dom_event_to_js, &le, cap);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_doc_doctype(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const GravityNodeId root = gravity_document_root(doc);
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, root);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_DOCUMENT_TYPE) {
            return make_doc_node_js(ctx, doc, rc, ch);
        }
    }
    return JS_NULL;
}

JSValue js_doc_compat_mode(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = resolve_this_doc(vm, this_val);
    if (doc != nullptr && gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES) {
        return JS_NewString(ctx, "BackCompat");
    }
    return JS_NewString(ctx, "CSS1Compat");
}

JSValue js_doc_get_url(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (!rc && vm != nullptr && vm->host.get_page_url != nullptr) {
        const GravityStrSpan sp = vm->host.get_page_url(vm->host.host_ctx);
        if (sp.data != nullptr && sp.length > 0U) return JS_NewStringLen(ctx, sp.data, sp.length);
    }
    (void)doc;
    return JS_NewString(ctx, "about:blank");
}

JSValue js_doc_get_content_type(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm != nullptr) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(
                JS_GetOpaque(this_val, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr && !dw->rc->content_type.empty()) {
                return JS_NewStringLen(ctx, dw->rc->content_type.data(), dw->rc->content_type.size());
            }
        }
    }
    return JS_NewString(ctx, "text/html");
}

JSValue js_doc_charset(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = resolve_this_doc(vm, this_val);
    if (doc != nullptr) {
        GravityCssSelectorList* sel = nullptr;
        if (gravity_css_parse_selector("meta", 4U, nullptr, &sel) == GRAVITY_OK && sel != nullptr) {
            GravityNodeId* nodes = nullptr;
            size_t cnt = 0U;
            if (gravity_css_query_selector_all(sel, doc, GRAVITY_NODE_INVALID, nullptr, &nodes, &cnt) == GRAVITY_OK) {
                for (size_t i = 0U; i < cnt; ++i) {
                    GravityStrSpan cs{};
                    if (elem_get_attr_ci(doc, nodes[i], "charset", &cs) && cs.data && cs.length > 0U) {
                        const GravityEncodingId eid = gravity_encoding_from_label(cs.data, cs.length);
                        if (eid != GRAVITY_ENC_UNKNOWN) {
                            const char* nm = gravity_encoding_name(eid);
                            gravity_css_node_list_free(nullptr, nodes);
                            gravity_css_selector_destroy(sel);
                            return JS_NewString(ctx, nm != nullptr ? nm : "UTF-8");
                        }
                    }
                    GravityStrSpan eq{}, ct{};
                    if (elem_get_attr_ci(doc, nodes[i], "http-equiv", &eq) &&
                        gravity_str_eq_ascii_ci(eq, {"content-type", 12U}) &&
                        elem_get_attr_ci(doc, nodes[i], "content", &ct) && ct.data) {
                        const std::string_view csv(ct.data, ct.length);
                        for (size_t k = 0U; k + 8U <= csv.size(); ++k) {
                            if (gravity_str_eq_ascii_ci({csv.data() + k, 8U}, {"charset=", 8U})) {
                                std::string_view lbl = csv.substr(k + 8U);
                                if (!lbl.empty() && (lbl.front() == '"' || lbl.front() == '\'')) {
                                    const char q = lbl.front();
                                    lbl.remove_prefix(1U);
                                    const size_t e = lbl.find(q);
                                    if (e == std::string_view::npos) continue;
                                    lbl = lbl.substr(0U, e);
                                } else {
                                    const size_t e = lbl.find_first_of(" ;\t\r\n");
                                    if (e != std::string_view::npos) lbl = lbl.substr(0U, e);
                                }
                                const GravityEncodingId eid = gravity_encoding_from_label(lbl.data(), lbl.size());
                                if (eid != GRAVITY_ENC_UNKNOWN) {
                                    const char* nm = gravity_encoding_name(eid);
                                    gravity_css_node_list_free(nullptr, nodes);
                                    gravity_css_selector_destroy(sel);
                                    return JS_NewString(ctx, nm != nullptr ? nm : "UTF-8");
                                }
                            }
                        }
                    }
                }
                gravity_css_node_list_free(nullptr, nodes);
            }
            gravity_css_selector_destroy(sel);
        }
    }
    return JS_NewString(ctx, "UTF-8");
}

JSValue js_doc_create_doctype(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string nm = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    const std::string pid = argc >= 2 ? js_to_std_string(ctx, argv[1]) : std::string{};
    const std::string sid = argc >= 3 ? js_to_std_string(ctx, argv[2]) : std::string{};
    return make_doc_node_js(
        ctx, doc, rc,
        gravity_dom_create_doctype(doc, {nm.data(), nm.size()}, {pid.data(), pid.size()},
                                   {sid.data(), sid.size()}, false));
}

JSValue js_doc_current_script(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    if (!vm->script_exec_stack.empty()) {
        return make_element_js(ctx, vm->script_exec_stack.back());
    }
    if (vm->host.get_current_script == nullptr) return JS_NULL;
    const GravityNodeId sn = vm->host.get_current_script(vm->host.host_ctx);
    return (sn != GRAVITY_NODE_INVALID) ? make_element_js(ctx, sn) : JS_NULL;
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

JSValue js_doc_get_title(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NewString(ctx, "");
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector("title", 5U, nullptr, &sel) != GRAVITY_OK || sel == nullptr) {
        return JS_NewString(ctx, "");
    }
    const GravityNodeId tnode = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(sel);
    const std::string raw = collect_child_text_content(doc, tnode);
    std::string out;
    out.reserve(raw.size());
    bool in_ws = false;
    for (const char ch : raw) {
        const bool ws = (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r');
        if (ws) {
            if (!out.empty()) in_ws = true;
        } else {
            if (in_ws) {
                out.push_back(' ');
                in_ws = false;
            }
            out.push_back(ch);
        }
    }
    return JS_NewStringLen(ctx, out.data(), out.size());
}

JSValue js_doc_get_default_view(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm != nullptr) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(
                JS_GetOpaque(this_val, vm->detached_doc_class_id))) {
            if (dw->iframe_node != GRAVITY_NODE_INVALID && dw->rc != nullptr && dw->rc->has_browsing_context) {
                if (dw->rc->owns) {
                    return JS_GetGlobalObject(ctx);
                }
                JSValue el = make_element_js(ctx, dw->iframe_node);
                if (!JS_IsNull(el) && !JS_IsException(el)) {
                    JSValue cw = JS_GetPropertyStr(ctx, el, "contentWindow");
                    JS_FreeValue(ctx, el);
                    if (JS_IsObject(cw)) return cw;
                    JS_FreeValue(ctx, cw);
                } else {
                    JS_FreeValue(ctx, el);
                }
            }
            return JS_NULL;
        }
    }
    return JS_GetGlobalObject(ctx);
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

JSValue js_doc_get_elem(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    return doc != nullptr ? make_doc_node_js(ctx, doc, rc, gravity_document_element(doc)) : JS_NULL;
}

JSValue js_doc_body_single(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    GravityCssSelectorList* sel = nullptr;
    GravityNodeId body = GRAVITY_NODE_INVALID;
    if (gravity_css_parse_selector("body", 4U, nullptr, &sel) == GRAVITY_OK && sel != nullptr) {
        body = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
    }
    return make_doc_node_js(ctx, doc, rc, body);
}

JSValue js_doc_head_single(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    GravityCssSelectorList* sel = nullptr;
    GravityNodeId head = GRAVITY_NODE_INVALID;
    if (gravity_css_parse_selector("head", 4U, nullptr, &sel) == GRAVITY_OK && sel != nullptr) {
        head = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
    }
    return make_doc_node_js(ctx, doc, rc, head);
}

static GravityNodeId raw_active_node(QuickJsVmState* vm, GravityDocument* doc) noexcept {
    if (vm == nullptr) return GRAVITY_NODE_INVALID;
    GravityNodeId focused =
        (vm->host.get_focus_node != nullptr) ? vm->host.get_focus_node(vm->host.host_ctx) : GRAVITY_NODE_INVALID;
    if (focused == GRAVITY_NODE_INVALID && doc != nullptr) {
        focused = gravity_dom_focused_node(doc);
    }
    if (focused != GRAVITY_NODE_INVALID && doc != nullptr && is_node_connected_doc(doc, focused)) {
        return focused;
    }
    return GRAVITY_NODE_INVALID;
}

static GravityNodeId retarget_to_doc_tree(const GravityDocument* doc, GravityNodeId node) noexcept {
    GravityNodeId cur = node;
    while (doc != nullptr && cur != GRAVITY_NODE_INVALID) {
        const GravityNodeId r = gravity_dom_tree_root(doc, cur);
        if (gravity_dom_node_kind(doc, r) != GRAVITY_NODE_SHADOW_ROOT) break;
        cur = gravity_dom_shadow_host(doc, r);
    }
    return cur;
}

JSValue js_doc_active_element(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId focused = retarget_to_doc_tree(doc, raw_active_node(vm, doc));
    if (focused != GRAVITY_NODE_INVALID) {
        return make_element_js(ctx, focused);
    }
    if (doc != nullptr) {
        const GravityNodeId doc_el = gravity_document_element(doc);
        if (doc_el != GRAVITY_NODE_INVALID) {
            for (GravityNodeId c = gravity_dom_node_first_child(doc, doc_el);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                if (gravity_dom_node_kind(doc, c) == GRAVITY_NODE_ELEMENT &&
                    gravity_dom_node_namespace(doc, c) == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(doc, c) == GRAVITY_ATOM_BODY) {
                    return make_element_js(ctx, c);
                }
            }
            return make_element_js(ctx, doc_el);
        }
    }
    return JS_NULL;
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
    constexpr uint64_t kPerfQuantumUs = 100ULL;
    constexpr double kUsPerMs = 1000.0;
    const uint64_t host_ms = (vm != nullptr && vm->host.now_ms != nullptr) ? vm->host.now_ms(vm->host.host_ctx) : 0ULL;
    const auto now_tp = std::chrono::steady_clock::now();
    uint64_t wall_us = 0ULL;
    if (vm != nullptr) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now_tp - vm->perf_epoch).count();
        wall_us = elapsed > 0 ? (static_cast<uint64_t>(elapsed) / kPerfQuantumUs) * kPerfQuantumUs : 0ULL;
        if (host_ms > vm->last_host_ms) vm->last_host_ms = host_ms;
    }
    const double base_ms = vm != nullptr ? static_cast<double>(vm->last_host_ms) : static_cast<double>(host_ms);
    return JS_NewFloat64(ctx, base_ms + static_cast<double>(wall_us) / kUsPerMs);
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

JSValue query_computed_style_raw(JSContext* ctx,
                                     QuickJsVmState* vm,
                                     JSValueConst el_js,
                                     std::string_view pseudo) {
    GravityDocument* elem_doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, el_js, &elem_doc);
    std::string_view css_view;
    if (vm != nullptr && node != GRAVITY_NODE_INVALID) {
        if (vm->cs_buf.size() < kComputedStyleBufSize) vm->cs_buf.assign(kComputedStyleBufSize, '\0');
        size_t out_len = 0U;
        auto query_cs = [&]() -> bool {
            if (!pseudo.empty() && elem_doc != nullptr &&
                vm->host.get_pseudo_computed_style_text != nullptr) {
                return vm->host.get_pseudo_computed_style_text(
                    elem_doc, node, pseudo.data(), pseudo.size(), vm->cs_buf.data(),
                    vm->cs_buf.size(), &out_len, vm->host.host_ctx);
            }
            if (elem_doc != nullptr && vm->host.get_doc_computed_style_text != nullptr) {
                return vm->host.get_doc_computed_style_text(
                    elem_doc, node, vm->cs_buf.data(), vm->cs_buf.size(), &out_len, vm->host.host_ctx);
            }
            if (vm->host.get_computed_style_text != nullptr) {
                return vm->host.get_computed_style_text(
                    node, vm->cs_buf.data(), vm->cs_buf.size(), &out_len, vm->host.host_ctx);
            }
            return false;
        };
        bool ok = query_cs();
        if (!ok && out_len >= vm->cs_buf.size() && out_len < kComputedStyleBufSize * 32U) {
            vm->cs_buf.resize(out_len + 1U, '\0');
            ok = query_cs();
        }
        if (ok) css_view = std::string_view(vm->cs_buf.data(), std::min(out_len, vm->cs_buf.size()));
    }
    return JS_NewStringLen(ctx, css_view.data() ? css_view.data() : "", css_view.size());
}

JSValue js_query_computed_style_raw(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewString(ctx, "");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::string pseudo;
    if (argc >= 2 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        pseudo = js_to_std_string(ctx, argv[1]);
    }
    return query_computed_style_raw(ctx, vm, argv[0], pseudo);
}

JSValue js_query_ua_cs_raw(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewString(ctx, "");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.get_ua_default_style_text == nullptr) return JS_NewString(ctx, "");
    GravityDocument* elem_doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, argv[0], &elem_doc);
    if (node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    size_t out_len = 0U;
    if (vm->cs_buf.empty()) vm->cs_buf.resize(kComputedStyleBufSize, '\0');
    bool ok = vm->host.get_ua_default_style_text(
        elem_doc, node, vm->cs_buf.data(), vm->cs_buf.size(), &out_len, vm->host.host_ctx);
    if (!ok && out_len >= vm->cs_buf.size() && out_len < kComputedStyleBufSize * 32U) {
        vm->cs_buf.resize(out_len + 1U, '\0');
        ok = vm->host.get_ua_default_style_text(
            elem_doc, node, vm->cs_buf.data(), vm->cs_buf.size(), &out_len, vm->host.host_ctx);
    }
    if (!ok) return JS_NewString(ctx, "");
    return JS_NewStringLen(ctx, vm->cs_buf.data(), std::min(out_len, vm->cs_buf.size()));
}

JSValue js_sync_adopted_sheets(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2 || !JS_IsArray(argv[1])) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.set_adopted_stylesheets == nullptr) return JS_UNDEFINED;
    GravityDocument* target_doc = nullptr;
    GravityNodeId scope_node = GRAVITY_NODE_INVALID;
    if (!JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0])) {
        const GravityNodeId raw_id = resolve_doc_node(vm, argv[0], &target_doc);
        if (target_doc != nullptr && raw_id != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(target_doc, raw_id) == GRAVITY_NODE_SHADOW_ROOT) {
            scope_node = raw_id;
        }
    }
    JSValue len_v = JS_GetPropertyStr(ctx, argv[1], "length");
    uint32_t cnt = 0U;
    (void)JS_ToUint32(ctx, &cnt, len_v);
    JS_FreeValue(ctx, len_v);
    std::vector<std::string> texts;
    std::vector<const char*> ptrs;
    std::vector<size_t> lens;
    texts.reserve(cnt);
    ptrs.reserve(cnt);
    lens.reserve(cnt);
    for (uint32_t i = 0U; i < cnt; ++i) {
        JSValue item = JS_GetPropertyUint32(ctx, argv[1], i);
        texts.push_back(js_to_std_string(ctx, item));
        JS_FreeValue(ctx, item);
    }
    for (const std::string& t : texts) {
        ptrs.push_back(t.data());
        lens.push_back(t.size());
    }
    (void)vm->host.set_adopted_stylesheets(
        target_doc, scope_node, ptrs.empty() ? nullptr : ptrs.data(),
        lens.empty() ? nullptr : lens.data(), ptrs.size(), vm->host.host_ctx);
    return JS_UNDEFINED;
}

JSValue js_mark_node_dirty(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_UNDEFINED;
    GravityDocument* elem_doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, argv[0], &elem_doc);
    if (elem_doc != nullptr && node != GRAVITY_NODE_INVALID) {
        gravity_dom_mark_dirty(elem_doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

JSValue js_style_epoch(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.get_style_epoch == nullptr) return JS_NewInt64(ctx, 0);
    GravityDocument* elem_doc = nullptr;
    if (argc >= 1 && !JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0])) {
        (void)resolve_doc_node(vm, argv[0], &elem_doc);
    }
    const uint64_t ep = vm->host.get_style_epoch(elem_doc, vm->host.host_ctx);
    return JS_NewInt64(ctx, static_cast<int64_t>(ep));
}

JSValue js_computed_size_keyword(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.get_computed_size_keyword == nullptr || argc < 2) {
        return JS_NewString(ctx, "");
    }
    GravityDocument* elem_doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, argv[0], &elem_doc);
    if (node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    const std::string prop = js_to_std_string(ctx, argv[1]);
    if (prop.empty()) return JS_NewString(ctx, "");
    const char* kw = vm->host.get_computed_size_keyword(
        elem_doc, node, prop.data(), prop.size(), vm->host.host_ctx);
    return JS_NewString(ctx, kw != nullptr ? kw : "");
}

JSValue js_native_register_font_bytes(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JSValue ret = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ret, "ok", JS_FALSE);
    if (argc < 2) return ret;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.register_font_bytes == nullptr) return ret;
    const std::string fam = js_to_std_string(ctx, argv[0]);
    size_t byte_len = 0U;
    const uint8_t* bytes = JS_GetArrayBuffer(ctx, &byte_len, argv[1]);
    size_t byte_off = 0U;
    size_t bpe = 0U;
    JSValue view_buf = JS_UNDEFINED;
    if (bytes == nullptr) {
        view_buf = JS_GetTypedArrayBuffer(ctx, argv[1], &byte_off, &byte_len, &bpe);
        if (!JS_IsException(view_buf) && !JS_IsUndefined(view_buf)) {
            size_t total_len = 0U;
            const uint8_t* base = JS_GetArrayBuffer(ctx, &total_len, view_buf);
            if (base != nullptr && byte_off + byte_len <= total_len) {
                bytes = base + byte_off;
            }
        } else {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        }
    }
    const std::string style_s = (argc >= 3 && !JS_IsNull(argv[2]) && !JS_IsUndefined(argv[2]))
                                    ? js_to_std_string(ctx, argv[2])
                                    : std::string("normal");
    int32_t weight_i = 400;
    if (argc >= 4 && !JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) {
        (void)JS_ToInt32(ctx, &weight_i, argv[3]);
    }
    const std::string integ_s = (argc >= 5 && !JS_IsNull(argv[4]) && !JS_IsUndefined(argv[4]))
                                    ? js_to_std_string(ctx, argv[4])
                                    : std::string();
    float ch_r = 0.0F;
    float lh_r = 0.0F;
    const bool ok = (bytes != nullptr && byte_len > 0U && !fam.empty())
                        ? vm->host.register_font_bytes(
                              fam.data(), fam.size(), bytes, byte_len, style_s.data(), style_s.size(),
                              weight_i, integ_s.empty() ? nullptr : integ_s.data(), integ_s.size(),
                              &ch_r, &lh_r, vm->host.host_ctx)
                        : false;
    if (!JS_IsUndefined(view_buf) && !JS_IsException(view_buf)) JS_FreeValue(ctx, view_buf);
    JS_SetPropertyStr(ctx, ret, "ok", JS_NewBool(ctx, ok));
    JS_SetPropertyStr(ctx, ret, "chRatio", JS_NewFloat64(ctx, ch_r));
    JS_SetPropertyStr(ctx, ret, "lhRatio", JS_NewFloat64(ctx, lh_r));
    return ret;
}

JSValue js_get_computed_style(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewObject(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::string pseudo;
    if (argc >= 2 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        pseudo = js_to_std_string(ctx, argv[1]);
    }
    JSValue s_val = query_computed_style_raw(ctx, vm, argv[0], pseudo);
    if (vm != nullptr && JS_IsFunction(ctx, vm->make_computed_style_fn)) {
        JSValue p_val = pseudo.empty() ? JS_NewString(ctx, "")
                                       : JS_NewStringLen(ctx, pseudo.data(), pseudo.size());
        JSValue fn_argv[3] = {s_val, argv[0], p_val};
        JSValue res = JS_Call(ctx, vm->make_computed_style_fn, JS_UNDEFINED, 3, fn_argv);
        JS_FreeValue(ctx, s_val);
        JS_FreeValue(ctx, p_val);
        if (!JS_IsException(res)) return res;
        JS_FreeValue(ctx, res);
    } else {
        JS_FreeValue(ctx, s_val);
    }
    return JS_NewObject(ctx);
}

/* ---------- Fetch (Async-first + tick drained cleanly) ---------- */

JSValue build_fetch_response_obj(JSContext* ctx, uint16_t status, const uint8_t* body, size_t len) {
    JSValue resp_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, resp_obj, "status", JS_NewInt32(ctx, static_cast<int32_t>(status)));
    JS_SetPropertyStr(ctx, resp_obj, "ok",
                      JS_NewBool(ctx, status >= kHttpOkMin && status <= kHttpOkMax));
    JS_SetPropertyStr(ctx, resp_obj, "_bodyText",
                      JS_NewStringLen(ctx, body != nullptr ? reinterpret_cast<const char*>(body) : "", len));
    static constexpr uint8_t kEmptyByte = 0U;
    JSValue ab = JS_NewArrayBufferCopy(ctx, (body != nullptr && len > 0U) ? body : &kEmptyByte, len);
    JS_SetPropertyStr(ctx, resp_obj, "_bodyBuf", ab);
    auto text_fn = [](JSContext* c, JSValueConst this_v, int, JSValueConst*) -> JSValue {
        JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
        JSValue p = JS_NewPromiseCapability(c, rf);
        JSValue b = JS_GetPropertyStr(c, this_v, "_bodyText");
        JSValue r = JS_Call(c, rf[0], JS_UNDEFINED, 1, &b);
        JS_FreeValue(c, r); JS_FreeValue(c, b);
        JS_FreeValue(c, rf[0]); JS_FreeValue(c, rf[1]);
        return p;
    };
    auto ab_fn = [](JSContext* c, JSValueConst this_v, int, JSValueConst*) -> JSValue {
        JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
        JSValue p = JS_NewPromiseCapability(c, rf);
        JSValue b = JS_GetPropertyStr(c, this_v, "_bodyBuf");
        size_t blen = 0U;
        const uint8_t* bp = JS_GetArrayBuffer(c, &blen, b);
        static constexpr uint8_t kZeroB = 0U;
        JSValue copy = JS_NewArrayBufferCopy(c, (bp != nullptr && blen > 0U) ? bp : &kZeroB, blen);
        JSValue r = JS_Call(c, rf[0], JS_UNDEFINED, 1, &copy);
        JS_FreeValue(c, r); JS_FreeValue(c, copy); JS_FreeValue(c, b);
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
    JS_SetPropertyStr(ctx, resp_obj, "arrayBuffer", JS_NewCFunction(ctx, ab_fn, "arrayBuffer", 0));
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
    uint8_t cred_mode = 1U; /* GRAVITY_CREDENTIALS_SAME_ORIGIN */
    if (argc >= 2 && JS_IsObject(argv[1])) {
        JSValue mv = JS_GetPropertyStr(ctx, argv[1], "method");
        if (!JS_IsUndefined(mv) && !JS_IsNull(mv)) method = js_to_std_string(ctx, mv);
        JS_FreeValue(ctx, mv);
        JSValue bv = JS_GetPropertyStr(ctx, argv[1], "body");
        if (!JS_IsUndefined(bv) && !JS_IsNull(bv)) req_body = js_to_std_string(ctx, bv);
        JS_FreeValue(ctx, bv);
        JSValue cv = JS_GetPropertyStr(ctx, argv[1], "credentials");
        if (!JS_IsUndefined(cv) && !JS_IsNull(cv)) {
            const std::string cs = js_to_std_string(ctx, cv);
            if (cs == "omit") cred_mode = 0U;
            else if (cs == "include") cred_mode = 2U;
            else cred_mode = 1U;
        }
        JS_FreeValue(ctx, cv);
    }

    if (vm->host.begin_async_fetch_opts != nullptr) {
        const uint32_t f_id = vm->next_cb_id++;
        vm->pending_fetches.emplace(f_id, JsPendingFetch{resolving[0], resolving[1]});
        const GravityStatus st = vm->host.begin_async_fetch_opts(
            url_str.data(), url_str.size(), method.data(), method.size(),
            nullptr, 0U, reinterpret_cast<const uint8_t*>(req_body.data()), req_body.size(),
            cred_mode, f_id, vm->host.host_ctx);
        if (st == GRAVITY_OK) return promise;
        vm->pending_fetches.erase(f_id);
        return reject_str(gravity_status_string(st));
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

JSValue js_url_to_string(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    JSValue h = JS_GetPropertyStr(ctx, this_val, "href");
    if (JS_IsUndefined(h) || JS_IsNull(h)) {
        JS_FreeValue(ctx, h);
        return JS_NewString(ctx, "");
    }
    return h;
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
        if (w->vm != nullptr) {
            std::erase(w->vm->active_observers, w);
        }
        w->js_obj = JS_UNDEFINED;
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

JSValue make_mutation_node_js(JSContext* jctx,
                              QuickJsVmState* vm,
                              GravityDocument* doc,
                              const std::shared_ptr<DetachedDocRc>& rc,
                              GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    if (node == gravity_document_root(doc)) {
        if (!rc) {
            JSValue global = JS_GetGlobalObject(jctx);
            JSValue d = JS_GetPropertyStr(jctx, global, "document");
            JS_FreeValue(jctx, global);
            return d;
        }
        if (vm != nullptr) {
            for (const auto& ikv : vm->iframe_doc_wrappers) {
                if (auto* dw = static_cast<JsDetachedDocWrap*>(
                        JS_GetOpaque(ikv.second, vm->detached_doc_class_id))) {
                    if (dw->rc != nullptr && dw->rc.get() == rc.get()) {
                        return JS_DupValue(jctx, ikv.second);
                    }
                }
            }
        }
    }
    return make_doc_node_js(jctx, doc, rc, node);
}

JSValue build_mutation_records_js(JSContext* jctx,
                                  GravityDocument* doc,
                                  const std::shared_ptr<DetachedDocRc>& rc,
                                  const GravityMutationRecord* recs,
                                  size_t cnt,
                                  const JsMutationObserverWrap* mw) {
    QuickJsVmState* vm = vm_from_ctx(jctx);
    JSValue arr = JS_NewArray(jctx);
    uint32_t out_i = 0U;
    for (size_t i = 0U; i < cnt; ++i) {
        if (mw != nullptr && mw->has_attr_filter && recs[i].kind == GRAVITY_MUTATION_ATTRIBUTES) {
            const std::string_view anm(
                recs[i].attribute_name.data != nullptr ? recs[i].attribute_name.data : "",
                recs[i].attribute_name.length);
            bool match = false;
            for (const std::string& f : mw->attr_filter) {
                if (f == anm) { match = true; break; }
            }
            if (!match) continue;
        }
        JSValue r = JS_NewObject(jctx);
        if (vm != nullptr && !JS_IsUndefined(vm->mutation_record_proto)) {
            (void)JS_SetPrototype(jctx, r, vm->mutation_record_proto);
        }
        const char* t = (recs[i].kind == GRAVITY_MUTATION_ATTRIBUTES) ? "attributes"
                        : (recs[i].kind == GRAVITY_MUTATION_CHARACTER_DATA) ? "characterData"
                                                                            : "childList";
        JS_SetPropertyStr(jctx, r, "type", JS_NewString(jctx, t));
        JS_SetPropertyStr(jctx, r, "target", make_mutation_node_js(jctx, vm, doc, rc, recs[i].target));
        JS_SetPropertyStr(
            jctx, r, "attributeName",
            recs[i].attribute_name.data != nullptr
                ? JS_NewStringLen(jctx, recs[i].attribute_name.data, recs[i].attribute_name.length)
                : JS_NULL);
        const std::string attr_ns_uri =
            (recs[i].kind == GRAVITY_MUTATION_ATTRIBUTES) ? ns_uri_vm(vm, recs[i].attribute_ns) : std::string{};
        JS_SetPropertyStr(
            jctx, r, "attributeNamespace",
            !attr_ns_uri.empty() ? JS_NewStringLen(jctx, attr_ns_uri.data(), attr_ns_uri.size()) : JS_NULL);
        JS_SetPropertyStr(
            jctx, r, "oldValue",
            recs[i].old_value.data != nullptr
                ? JS_NewStringLen(jctx, recs[i].old_value.data, recs[i].old_value.length)
                : JS_NULL);
        JSValue added = JS_NewArray(jctx);
        for (size_t ai = 0U; ai < recs[i].added_count; ++ai) {
            JS_SetPropertyUint32(jctx, added, static_cast<uint32_t>(ai),
                                 make_doc_node_js(jctx, doc, rc, recs[i].added_nodes[ai]));
        }
        JS_SetPropertyStr(jctx, r, "addedNodes", added);
        JSValue removed = JS_NewArray(jctx);
        for (size_t ri = 0U; ri < recs[i].removed_count; ++ri) {
            JS_SetPropertyUint32(jctx, removed, static_cast<uint32_t>(ri),
                                 make_doc_node_js(jctx, doc, rc, recs[i].removed_nodes[ri]));
        }
        JS_SetPropertyStr(jctx, r, "removedNodes", removed);
        JS_SetPropertyStr(jctx, r, "previousSibling",
                          make_doc_node_js(jctx, doc, rc, recs[i].previous_sibling));
        JS_SetPropertyStr(jctx, r, "nextSibling",
                          make_doc_node_js(jctx, doc, rc, recs[i].next_sibling));
        JS_SetPropertyUint32(jctx, arr, out_i++, r);
    }
    return arr;
}

void on_dom_mutation_cb(GravityMutationObserver*, const GravityMutationRecord* recs, size_t cnt, void* ctx) {
    auto* w = static_cast<JsMutationObserverWrap*>(ctx);
    if (w == nullptr || w->vm == nullptr || w->vm->ctx == nullptr || w->vm->destroying) return;
    JSContext* jctx = w->vm->ctx;
    GravityDocument* doc = gravity_dom_mutation_observer_document(w->obs);
    if (doc == nullptr) return;
    JSValue arr = build_mutation_records_js(jctx, doc, w->obs_rc, recs, cnt, w);
    uint32_t arr_len = 0U;
    JSValue len_v = JS_GetPropertyStr(jctx, arr, "length");
    (void)JS_ToUint32(jctx, &arr_len, len_v);
    JS_FreeValue(jctx, len_v);
    if (arr_len > 0U) {
        JSValue this_obs = JS_IsUndefined(w->js_obj) ? JS_UNDEFINED : w->js_obj;
        JSValueConst args[2] = {arr, this_obs};
        JSValue res = JS_Call(jctx, w->cb, this_obs, 2, args);
        if (JS_IsException(res)) report_uncaught_js_exception(w->vm, w->cb);
        JS_FreeValue(jctx, res);
    }
    JS_FreeValue(jctx, arr);
}

JSValue js_mo_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "Callback required");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = new JsMutationObserverWrap{};
    w->vm = vm;
    w->cb = JS_DupValue(ctx, argv[0]);
    if (vm != nullptr) vm->active_observers.push_back(w);
    JSValue obj = JS_NewObjectClass(ctx, vm->mo_class_id);
    w->js_obj = obj;
    JS_SetOpaque(obj, w);
    auto mo_obs = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        if (ac < 1) return JS_ThrowTypeError(c, "MutationObserver.observe requires target");
        auto* vm2 = vm_from_ctx(c);
        auto* mw = static_cast<JsMutationObserverWrap*>(JS_GetOpaque(tv, vm2->mo_class_id));
        GravityDocument* tn_doc = nullptr;
        std::shared_ptr<DetachedDocRc> tn_rc;
        const GravityNodeId tn = resolve_doc_node(vm2, av[0], &tn_doc, &tn_rc);
        if (mw == nullptr || tn_doc == nullptr || tn == GRAVITY_NODE_INVALID) {
            return JS_ThrowTypeError(c, "MutationObserver.observe target must be a Node");
        }
        GravityMutationObserverInit init{};
        bool attr_explicit_false = false;
        bool cd_explicit_false = false;
        bool has_attr_filter = false;
        std::vector<std::string> filter_vals;
        if (ac >= 2 && JS_IsObject(av[1])) {
            auto has_prop = [&](const char* k, bool* out_val) -> bool {
                JSValue v = JS_GetPropertyStr(c, av[1], k);
                const bool pres = !JS_IsUndefined(v);
                if (pres && out_val != nullptr) *out_val = (JS_ToBool(c, v) > 0);
                JS_FreeValue(c, v);
                return pres;
            };
            (void)has_prop("childList", &init.child_list);
            bool attr_v = false;
            const bool has_attr = has_prop("attributes", &attr_v);
            init.attributes = attr_v;
            attr_explicit_false = (has_attr && !attr_v);
            bool cd_v = false;
            const bool has_cd = has_prop("characterData", &cd_v);
            init.character_data = cd_v;
            cd_explicit_false = (has_cd && !cd_v);
            (void)has_prop("subtree", &init.subtree);
            const bool has_attr_old = has_prop("attributeOldValue", &init.attribute_old_value);
            const bool has_cd_old = has_prop("characterDataOldValue", &init.character_data_old_value);
            JSValue fv = JS_GetPropertyStr(c, av[1], "attributeFilter");
            if (!JS_IsUndefined(fv)) {
                if (!JS_IsObject(fv)) {
                    JS_FreeValue(c, fv);
                    return JS_ThrowTypeError(c, "attributeFilter must be iterable");
                }
                has_attr_filter = true;
                JSValue lv = JS_GetPropertyStr(c, fv, "length");
                uint32_t flen = 0U;
                (void)JS_ToUint32(c, &flen, lv);
                JS_FreeValue(c, lv);
                for (uint32_t fi = 0U; fi < flen; ++fi) {
                    JSValue elem_v = JS_GetPropertyUint32(c, fv, fi);
                    filter_vals.push_back(js_to_std_string(c, elem_v));
                    JS_FreeValue(c, elem_v);
                }
            }
            JS_FreeValue(c, fv);
            if ((has_attr_old || has_attr_filter) && !has_attr) init.attributes = true;
            if (has_cd_old && !has_cd) init.character_data = true;
            if ((init.attribute_old_value || has_attr_filter) && attr_explicit_false) {
                return JS_ThrowTypeError(c, "attributes cannot be false when attributeOldValue/attributeFilter is set");
            }
            if (init.character_data_old_value && cd_explicit_false) {
                return JS_ThrowTypeError(c, "characterData cannot be false when characterDataOldValue is set");
            }
            if (!init.child_list && !init.attributes && !init.character_data) {
                return JS_ThrowTypeError(c, "MutationObserverInit must specify childList, attributes, or characterData");
            }
        } else if (ac >= 2 && !JS_IsUndefined(av[1]) && !JS_IsNull(av[1])) {
            return JS_ThrowTypeError(c, "MutationObserverInit must be an object");
        } else {
            return JS_ThrowTypeError(c, "MutationObserver.observe options required");
        }
        GravityDocument* cur_obs_doc = gravity_dom_mutation_observer_document(mw->obs);
        if (mw->obs != nullptr && cur_obs_doc != tn_doc) {
            gravity_dom_mutation_observer_destroy(mw->obs);
            mw->obs = nullptr;
        }
        if (mw->obs == nullptr) {
            mw->obs_rc = tn_rc;
            mw->obs = gravity_dom_mutation_observer_create_ex(tn_doc, &on_dom_mutation_cb, mw);
            if (mw->obs == nullptr) return JS_UNDEFINED;
        }
        mw->has_attr_filter = has_attr_filter;
        mw->attr_filter = std::move(filter_vals);
        if (gravity_dom_mutation_observer_observe(mw->obs, tn, init) == GRAVITY_OK &&
            JS_IsUndefined(mw->pinned_js_obj)) {
            mw->pinned_js_obj = JS_DupValue(c, tv);
        }
        return JS_UNDEFINED;
    };
    auto mo_dis = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* mw = static_cast<JsMutationObserverWrap*>(JS_GetOpaque(tv, vm2->mo_class_id));
        if (mw != nullptr) {
            if (mw->obs != nullptr) gravity_dom_mutation_observer_disconnect(mw->obs);
            if (!JS_IsUndefined(mw->pinned_js_obj)) {
                JSValue rel = mw->pinned_js_obj;
                mw->pinned_js_obj = JS_UNDEFINED;
                JS_FreeValue(c, rel);
            }
        }
        return JS_UNDEFINED;
    };
    auto mo_take = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* mw = static_cast<JsMutationObserverWrap*>(JS_GetOpaque(tv, vm2->mo_class_id));
        if (mw == nullptr || mw->obs == nullptr) return JS_NewArray(c);
        GravityDocument* doc = gravity_dom_mutation_observer_document(mw->obs);
        if (doc == nullptr) return JS_NewArray(c);
        GravityMutationRecord* recs = nullptr;
        size_t cnt = 0U;
        if (gravity_dom_mutation_observer_take_records(mw->obs, &recs, &cnt) != GRAVITY_OK ||
            recs == nullptr || cnt == 0U) {
            return JS_NewArray(c);
        }
        JSValue arr = build_mutation_records_js(c, doc, mw->obs_rc, recs, cnt, mw);
        gravity_dom_mutation_records_free(mw->obs, recs);
        return arr;
    };
    JS_SetPropertyStr(ctx, obj, "observe", JS_NewCFunction(ctx, mo_obs, "observe", 2));
    JS_SetPropertyStr(ctx, obj, "disconnect", JS_NewCFunction(ctx, mo_dis, "disconnect", 0));
    JS_SetPropertyStr(ctx, obj, "takeRecords", JS_NewCFunction(ctx, mo_take, "takeRecords", 0));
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
    JS_SetPropertyStr(ctx, proto, "hasAttributes", JS_NewCFunction(ctx, &js_elem_has_attributes, "hasAttributes", 0));
    JS_SetPropertyStr(ctx, proto, "toggleAttribute", JS_NewCFunction(ctx, &js_elem_toggle_attribute, "toggleAttribute", 2));
    JS_SetPropertyStr(ctx, proto, "getAttributeNames", JS_NewCFunction(ctx, &js_elem_get_attribute_names, "getAttributeNames", 0));
    JS_SetPropertyStr(ctx, proto, "getAttributeNS", JS_NewCFunction(ctx, &js_elem_get_attribute_ns, "getAttributeNS", 2));
    JS_SetPropertyStr(ctx, proto, "setAttributeNS", JS_NewCFunction(ctx, &js_elem_set_attribute_ns, "setAttributeNS", 3));
    JS_SetPropertyStr(ctx, proto, "removeAttributeNS", JS_NewCFunction(ctx, &js_elem_remove_attribute_ns, "removeAttributeNS", 2));
    JS_SetPropertyStr(ctx, proto, "hasAttributeNS", JS_NewCFunction(ctx, &js_elem_has_attribute_ns, "hasAttributeNS", 2));
    JS_SetPropertyStr(ctx, proto, "getAttributeNode", JS_NewCFunction(ctx, &js_elem_get_attribute_node, "getAttributeNode", 1));
    JS_SetPropertyStr(ctx, proto, "getAttributeNodeNS", JS_NewCFunction(ctx, &js_elem_get_attribute_node_ns, "getAttributeNodeNS", 2));
    JS_SetPropertyStr(ctx, proto, "setAttributeNode", JS_NewCFunction(ctx, &js_elem_set_attribute_node, "setAttributeNode", 1));
    JS_SetPropertyStr(ctx, proto, "setAttributeNodeNS", JS_NewCFunction(ctx, &js_elem_set_attribute_node, "setAttributeNodeNS", 1));
    JS_SetPropertyStr(ctx, proto, "removeAttributeNode", JS_NewCFunction(ctx, &js_elem_remove_attribute_node, "removeAttributeNode", 1));
    JS_SetPropertyStr(ctx, proto, "appendChild", JS_NewCFunction(ctx, &js_elem_append_child, "appendChild", 1));
    JS_SetPropertyStr(ctx, proto, "removeChild", JS_NewCFunction(ctx, &js_elem_remove_child, "removeChild", 1));
    JS_SetPropertyStr(ctx, proto, "insertBefore", JS_NewCFunction(ctx, &js_elem_insert_before, "insertBefore", 2));
    JS_SetPropertyStr(ctx, proto, "replaceChild", JS_NewCFunction(ctx, &js_elem_replace_child, "replaceChild", 2));
    JS_SetPropertyStr(ctx, proto, "cloneNode", JS_NewCFunction(ctx, &js_elem_clone_node, "cloneNode", 1));
    JS_SetPropertyStr(ctx, proto, "remove", JS_NewCFunction(ctx, &js_elem_remove, "remove", 0));
    JS_SetPropertyStr(ctx, proto, "contains", JS_NewCFunction(ctx, &js_elem_contains, "contains", 1));
    JS_SetPropertyStr(ctx, proto, "normalize", JS_NewCFunction(ctx, &js_node_normalize, "normalize", 0));
    JS_SetPropertyStr(ctx, proto, "isSameNode", JS_NewCFunction(ctx, &js_node_is_same_node, "isSameNode", 1));
    JS_SetPropertyStr(ctx, proto, "isEqualNode", JS_NewCFunction(ctx, &js_node_is_equal_node, "isEqualNode", 1));
    JS_SetPropertyStr(ctx, proto, "compareDocumentPosition", JS_NewCFunction(ctx, &js_node_compare_document_position, "compareDocumentPosition", 1));
    JS_SetPropertyStr(ctx, proto, "getRootNode", JS_NewCFunction(ctx, &js_node_get_root_node, "getRootNode", 1));
    JS_SetPropertyStr(ctx, proto, "insertAdjacentElement", JS_NewCFunction(ctx, &js_elem_insert_adjacent_element, "insertAdjacentElement", 2));
    JS_SetPropertyStr(ctx, proto, "insertAdjacentText", JS_NewCFunction(ctx, &js_elem_insert_adjacent_text, "insertAdjacentText", 2));
    JS_SetPropertyStr(ctx, proto, "insertAdjacentHTML", JS_NewCFunction(ctx, &js_elem_insert_adjacent_html, "insertAdjacentHTML", 2));
    JS_SetPropertyStr(ctx, proto, "splitText", JS_NewCFunction(ctx, &js_text_split_text, "splitText", 1));
    JS_SetPropertyStr(ctx, proto, "hasChildNodes", JS_NewCFunction(ctx, &js_elem_has_child_nodes, "hasChildNodes", 0));
    JS_SetPropertyStr(ctx, proto, "matches", JS_NewCFunction(ctx, &js_elem_matches, "matches", 1));
    JS_SetPropertyStr(ctx, proto, "closest", JS_NewCFunction(ctx, &js_elem_closest, "closest", 1));
    JS_SetPropertyStr(ctx, proto, "setHTMLUnsafe", JS_NewCFunction(ctx, &js_elem_set_html_unsafe, "setHTMLUnsafe", 1));
    JS_SetPropertyStr(ctx, proto, "substringData", JS_NewCFunction(ctx, &js_char_substring_data, "substringData", 2));
    JS_SetPropertyStr(ctx, proto, "appendData", JS_NewCFunction(ctx, &js_char_append_data, "appendData", 1));
    JS_SetPropertyStr(ctx, proto, "insertData", JS_NewCFunction(ctx, &js_char_insert_data, "insertData", 2));
    JS_SetPropertyStr(ctx, proto, "deleteData", JS_NewCFunction(ctx, &js_char_delete_data, "deleteData", 2));
    JS_SetPropertyStr(ctx, proto, "replaceData", JS_NewCFunction(ctx, &js_char_replace_data, "replaceData", 3));
    JS_SetPropertyStr(ctx, proto, "querySelector", JS_NewCFunction(ctx, &js_elem_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, proto, "querySelectorAll", JS_NewCFunction(ctx, &js_elem_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, proto, "getElementsByTagName", JS_NewCFunction(ctx, &js_elem_get_by_tag, "getElementsByTagName", 1));
    JS_SetPropertyStr(ctx, proto, "getElementsByTagNameNS", JS_NewCFunction(ctx, &js_elem_get_by_tag_ns, "getElementsByTagNameNS", 2));
    JS_SetPropertyStr(ctx, proto, "addEventListener", JS_NewCFunction(ctx, &js_elem_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "removeEventListener", JS_NewCFunction(ctx, &js_elem_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "dispatchEvent", JS_NewCFunction(ctx, &js_elem_dispatch_event, "dispatchEvent", 1));
    JS_SetPropertyStr(ctx, proto, "getBoundingClientRect", JS_NewCFunction(ctx, &js_elem_get_bounding_rect, "getBoundingClientRect", 0));
    JS_SetPropertyStr(ctx, proto, "getClientRects", JS_NewCFunction(ctx, &js_elem_get_client_rects, "getClientRects", 0));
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
    def_prop(proto, "wholeText", &js_text_whole_text, nullptr);
    def_prop(proto, "ownerDocument", &js_node_get_owner_document, nullptr);
    def_prop(proto, "className", &js_elem_get_class_name, &js_elem_set_class_name);
    def_prop(proto, "title", &js_elem_get_title, &js_elem_set_title);
    def_prop(proto, "rows", &js_table_get_rows, nullptr);
    def_prop(proto, "cells", &js_table_get_cells, nullptr);
    def_prop(proto, "tBodies", &js_table_get_tbodies, nullptr);
    def_prop(proto, "caption", &js_table_get_caption, nullptr);
    def_prop(proto, "tHead", &js_table_get_thead, nullptr);
    def_prop(proto, "tFoot", &js_table_get_tfoot, nullptr);
    def_prop(proto, "form", &js_elem_get_form, nullptr);
    def_prop(proto, "value", &js_elem_get_value, &js_elem_set_value);
    def_prop(proto, "checked", &js_elem_get_checked, &js_elem_set_checked);
    def_prop(proto, "disabled", &js_elem_get_disabled, &js_elem_set_disabled);
    def_prop(proto, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(proto, "innerText", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(proto, "innerHTML", &js_elem_get_inner_html, &js_elem_set_inner_html);
    def_prop(proto, "outerHTML", &js_elem_get_outer_html, &js_elem_set_outer_html);
    def_prop(proto, "tagName", &js_elem_get_tag_name, nullptr);
    def_prop(proto, "nodeName", &js_elem_get_node_name, nullptr);
    def_prop(proto, "localName", &js_elem_get_local_name, nullptr);
    def_prop(proto, "namespaceURI", &js_elem_get_namespace_uri, nullptr);
    def_prop(proto, "prefix", &js_elem_get_prefix, nullptr);
    def_prop(proto, "attributes", &js_elem_get_attributes, nullptr);
    def_prop(proto, "data", &js_elem_get_data, &js_elem_set_data);
    def_prop(proto, "target", &js_pi_get_target, nullptr);
    def_prop(proto, "nodeValue", &js_elem_get_data, &js_elem_set_data);
    def_prop(proto, "length", &js_elem_get_char_length, nullptr);
    def_prop(proto, "name", &js_doctype_name, nullptr);
    def_prop(proto, "publicId", &js_doctype_public_id, nullptr);
    def_prop(proto, "systemId", &js_doctype_system_id, nullptr);
    def_prop(proto, "href", &js_elem_get_href, &js_elem_set_href);
    def_prop(proto, "contentDocument", &js_elem_get_content_document, nullptr);
    def_prop(proto, "nodeType", &js_elem_get_node_type, nullptr);
    def_prop(proto, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(proto, "parentElement", &js_elem_get_parent_element, nullptr);
    def_prop(proto, "content", &js_elem_get_content, nullptr);
    def_prop(proto, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(proto, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(proto, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(proto, "lastElementChild", &js_elem_get_last_elem_child, nullptr);
    def_prop(proto, "childElementCount", &js_elem_get_child_elem_count, nullptr);
    def_prop(proto, "nextSibling", &js_elem_get_next_sibling, nullptr);
    def_prop(proto, "nextElementSibling", &js_elem_get_next_elem_sibling, nullptr);
    def_prop(proto, "previousSibling", &js_elem_get_prev_sibling, nullptr);
    def_prop(proto, "previousElementSibling", &js_elem_get_prev_elem_sibling, nullptr);
    def_prop(proto, "children", &js_elem_get_children, nullptr);
    def_prop(proto, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(proto, "offsetParent", &js_elem_offset_parent, nullptr);
    def_prop(proto, "offsetLeft", &js_elem_offset_left, nullptr);
    def_prop(proto, "offsetTop", &js_elem_offset_top, nullptr);
    def_prop(proto, "offsetWidth", &js_elem_offset_width, nullptr);
    def_prop(proto, "offsetHeight", &js_elem_offset_height, nullptr);
    def_prop(proto, "clientLeft", &js_elem_scroll_client_metric<0>, nullptr);
    def_prop(proto, "clientTop", &js_elem_scroll_client_metric<1>, nullptr);
    def_prop(proto, "clientWidth", &js_elem_scroll_client_metric<2>, nullptr);
    def_prop(proto, "clientHeight", &js_elem_scroll_client_metric<3>, nullptr);
    JS_SetPropertyStr(ctx, proto, "scrollIntoView", JS_NewCFunction(ctx, &js_elem_scroll_into_view, "scrollIntoView", 1));
    def_prop(proto, "scrollLeft", &js_elem_get_scroll_left, &js_elem_set_scroll_left);
    def_prop(proto, "scrollTop", &js_elem_get_scroll_top, &js_elem_set_scroll_top);
    def_prop(proto, "scrollWidth", &js_elem_scroll_client_metric<4>, nullptr);
    def_prop(proto, "scrollHeight", &js_elem_scroll_client_metric<5>, nullptr);
    def_prop(proto, "shadowRoot", &js_elem_get_shadow_root, nullptr);
    def_prop(proto, "host", &js_elem_get_shadow_host, nullptr);
    def_prop(proto, "mode", &js_elem_get_shadow_mode, nullptr);
    def_prop(proto, "slot", &js_elem_get_slot_attr, &js_elem_set_slot_attr);
    def_prop(proto, "assignedSlot", &js_elem_get_assigned_slot, nullptr);
    JS_SetClassProto(ctx, vm->element_class_id, JS_DupValue(ctx, proto));

    JSValue de_proto = JS_NewObject(ctx);
    (void)JS_SetPrototype(ctx, de_proto, proto);
    JS_SetClassProto(ctx, vm->detached_elem_class_id, de_proto);
    JS_FreeValue(ctx, proto);

    JSValue dd_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, dd_proto, "open", JS_NewCFunction(ctx, &js_doc_open, "open", 0));
    JS_SetPropertyStr(ctx, dd_proto, "write", JS_NewCFunction(ctx, &js_doc_write, "write", 1));
    JS_SetPropertyStr(ctx, dd_proto, "close", JS_NewCFunction(ctx, &js_doc_close, "close", 0));
    JS_SetPropertyStr(ctx, dd_proto, "querySelector", JS_NewCFunction(ctx, &js_doc_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, dd_proto, "querySelectorAll", JS_NewCFunction(ctx, &js_doc_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getElementById", JS_NewCFunction(ctx, &js_doc_get_element_by_id, "getElementById", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getElementsByTagName", JS_NewCFunction(ctx, &js_elem_get_by_tag, "getElementsByTagName", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getElementsByTagNameNS", JS_NewCFunction(ctx, &js_elem_get_by_tag_ns, "getElementsByTagNameNS", 2));
    JS_SetPropertyStr(ctx, dd_proto, "createElement", JS_NewCFunction(ctx, &js_doc_create_element, "createElement", 1));
    JS_SetPropertyStr(ctx, dd_proto, "createElementNS", JS_NewCFunction(ctx, &js_doc_create_element_ns, "createElementNS", 2));
    JS_SetPropertyStr(ctx, dd_proto, "createTextNode", JS_NewCFunction(ctx, &js_doc_create_text_node, "createTextNode", 1));
    JS_SetPropertyStr(ctx, dd_proto, "createComment", JS_NewCFunction(ctx, &js_doc_create_comment, "createComment", 1));
    JS_SetPropertyStr(ctx, dd_proto, "createProcessingInstruction", JS_NewCFunction(ctx, &js_doc_create_pi, "createProcessingInstruction", 2));
    JS_SetPropertyStr(ctx, dd_proto, "createCDATASection", JS_NewCFunction(ctx, &js_doc_create_cdata_section, "createCDATASection", 1));
    JS_SetPropertyStr(ctx, dd_proto, "createDocumentFragment", JS_NewCFunction(ctx, &js_doc_create_fragment, "createDocumentFragment", 0));
    JS_SetPropertyStr(ctx, dd_proto, "importNode", JS_NewCFunction(ctx, &js_doc_import_node, "importNode", 2));
    JS_SetPropertyStr(ctx, dd_proto, "adoptNode", JS_NewCFunction(ctx, &js_doc_adopt_node, "adoptNode", 1));
    JS_SetPropertyStr(ctx, dd_proto, "appendChild", JS_NewCFunction(ctx, &js_elem_append_child, "appendChild", 1));
    JS_SetPropertyStr(ctx, dd_proto, "removeChild", JS_NewCFunction(ctx, &js_elem_remove_child, "removeChild", 1));
    JS_SetPropertyStr(ctx, dd_proto, "insertBefore", JS_NewCFunction(ctx, &js_elem_insert_before, "insertBefore", 2));
    JS_SetPropertyStr(ctx, dd_proto, "replaceChild", JS_NewCFunction(ctx, &js_elem_replace_child, "replaceChild", 2));
    JS_SetPropertyStr(ctx, dd_proto, "cloneNode", JS_NewCFunction(ctx, &js_elem_clone_node, "cloneNode", 1));
    JS_SetPropertyStr(ctx, dd_proto, "contains", JS_NewCFunction(ctx, &js_elem_contains, "contains", 1));
    JS_SetPropertyStr(ctx, dd_proto, "normalize", JS_NewCFunction(ctx, &js_node_normalize, "normalize", 0));
    JS_SetPropertyStr(ctx, dd_proto, "isSameNode", JS_NewCFunction(ctx, &js_node_is_same_node, "isSameNode", 1));
    JS_SetPropertyStr(ctx, dd_proto, "isEqualNode", JS_NewCFunction(ctx, &js_node_is_equal_node, "isEqualNode", 1));
    JS_SetPropertyStr(ctx, dd_proto, "compareDocumentPosition", JS_NewCFunction(ctx, &js_node_compare_document_position, "compareDocumentPosition", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getRootNode", JS_NewCFunction(ctx, &js_node_get_root_node, "getRootNode", 1));
    JS_SetPropertyStr(ctx, dd_proto, "hasChildNodes", JS_NewCFunction(ctx, &js_elem_has_child_nodes, "hasChildNodes", 0));
    JS_SetPropertyStr(ctx, dd_proto, "addEventListener", JS_NewCFunction(ctx, &js_elem_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, dd_proto, "removeEventListener", JS_NewCFunction(ctx, &js_elem_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, dd_proto, "dispatchEvent", JS_NewCFunction(ctx, &js_elem_dispatch_event, "dispatchEvent", 1));
    def_prop(dd_proto, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(dd_proto, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(dd_proto, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(dd_proto, "lastElementChild", &js_elem_get_last_elem_child, nullptr);
    def_prop(dd_proto, "childElementCount", &js_elem_get_child_elem_count, nullptr);
    def_prop(dd_proto, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(dd_proto, "parentElement", &js_elem_get_parent_element, nullptr);
    def_prop(dd_proto, "ownerDocument", &js_node_get_owner_document, nullptr);
    def_prop(dd_proto, "URL", &js_doc_get_url, nullptr);
    def_prop(dd_proto, "documentURI", &js_doc_get_url, nullptr);
    def_prop(dd_proto, "contentType", &js_doc_get_content_type, nullptr);
    def_prop(dd_proto, "documentElement", &js_doc_get_elem, nullptr);
    def_prop(dd_proto, "head", &js_doc_head_single, nullptr);
    def_prop(dd_proto, "body", &js_doc_body_single, nullptr);
    def_prop(dd_proto, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(dd_proto, "children", &js_elem_get_children, nullptr);
    def_prop(dd_proto, "doctype", &js_doc_doctype, nullptr);
    JS_SetPropertyStr(ctx, dd_proto, "_createDoctype", JS_NewCFunction(ctx, &js_doc_create_doctype, "_createDoctype", 3));
    def_prop(dd_proto, "compatMode", &js_doc_compat_mode, nullptr);
    def_prop(dd_proto, "characterSet", &js_doc_charset, nullptr);
    def_prop(dd_proto, "charset", &js_doc_charset, nullptr);
    def_prop(dd_proto, "inputEncoding", &js_doc_charset, nullptr);
    def_prop(dd_proto, "nodeType", &js_elem_get_node_type, nullptr);
    def_prop(dd_proto, "nodeName", &js_elem_get_node_name, nullptr);
    def_prop(dd_proto, "nodeValue", &js_elem_get_data, &js_elem_set_data);
    def_prop(dd_proto, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(dd_proto, "title", &js_doc_get_title, &js_doc_set_title);
    def_prop(dd_proto, "defaultView", &js_doc_get_default_view, nullptr);
    JS_SetPropertyStr(ctx, dd_proto, "readyState", JS_NewString(ctx, "complete"));
    JS_SetClassProto(ctx, vm->detached_doc_class_id, JS_DupValue(ctx, dd_proto));

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "_gravityDetachedDocProto", dd_proto);
    JSValue doc_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, doc_obj, "open", JS_NewCFunction(ctx, &js_doc_open, "open", 0));
    JS_SetPropertyStr(ctx, doc_obj, "write", JS_NewCFunction(ctx, &js_doc_write, "write", 1));
    JS_SetPropertyStr(ctx, doc_obj, "close", JS_NewCFunction(ctx, &js_doc_close, "close", 0));
    JS_SetPropertyStr(ctx, doc_obj, "querySelector", JS_NewCFunction(ctx, &js_doc_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, doc_obj, "querySelectorAll", JS_NewCFunction(ctx, &js_doc_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, doc_obj, "getElementById", JS_NewCFunction(ctx, &js_doc_get_element_by_id, "getElementById", 1));
    JS_SetPropertyStr(ctx, doc_obj, "getElementsByTagName", JS_NewCFunction(ctx, &js_elem_get_by_tag, "getElementsByTagName", 1));
    JS_SetPropertyStr(ctx, doc_obj, "getElementsByTagNameNS", JS_NewCFunction(ctx, &js_elem_get_by_tag_ns, "getElementsByTagNameNS", 2));
    JS_SetPropertyStr(ctx, doc_obj, "createElement", JS_NewCFunction(ctx, &js_doc_create_element, "createElement", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createElementNS", JS_NewCFunction(ctx, &js_doc_create_element_ns, "createElementNS", 2));
    JS_SetPropertyStr(ctx, doc_obj, "createTextNode", JS_NewCFunction(ctx, &js_doc_create_text_node, "createTextNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createComment", JS_NewCFunction(ctx, &js_doc_create_comment, "createComment", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createProcessingInstruction", JS_NewCFunction(ctx, &js_doc_create_pi, "createProcessingInstruction", 2));
    JS_SetPropertyStr(ctx, doc_obj, "createCDATASection", JS_NewCFunction(ctx, &js_doc_create_cdata_section, "createCDATASection", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createDocumentFragment", JS_NewCFunction(ctx, &js_doc_create_fragment, "createDocumentFragment", 0));
    JS_SetPropertyStr(ctx, doc_obj, "importNode", JS_NewCFunction(ctx, &js_doc_import_node, "importNode", 2));
    JS_SetPropertyStr(ctx, doc_obj, "adoptNode", JS_NewCFunction(ctx, &js_doc_adopt_node, "adoptNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "appendChild", JS_NewCFunction(ctx, &js_elem_append_child, "appendChild", 1));
    JS_SetPropertyStr(ctx, doc_obj, "removeChild", JS_NewCFunction(ctx, &js_elem_remove_child, "removeChild", 1));
    JS_SetPropertyStr(ctx, doc_obj, "insertBefore", JS_NewCFunction(ctx, &js_elem_insert_before, "insertBefore", 2));
    JS_SetPropertyStr(ctx, doc_obj, "replaceChild", JS_NewCFunction(ctx, &js_elem_replace_child, "replaceChild", 2));
    JS_SetPropertyStr(ctx, doc_obj, "cloneNode", JS_NewCFunction(ctx, &js_elem_clone_node, "cloneNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "contains", JS_NewCFunction(ctx, &js_elem_contains, "contains", 1));
    JS_SetPropertyStr(ctx, doc_obj, "normalize", JS_NewCFunction(ctx, &js_node_normalize, "normalize", 0));
    JS_SetPropertyStr(ctx, doc_obj, "isSameNode", JS_NewCFunction(ctx, &js_node_is_same_node, "isSameNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "isEqualNode", JS_NewCFunction(ctx, &js_node_is_equal_node, "isEqualNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "compareDocumentPosition", JS_NewCFunction(ctx, &js_node_compare_document_position, "compareDocumentPosition", 1));
    JS_SetPropertyStr(ctx, doc_obj, "getRootNode", JS_NewCFunction(ctx, &js_node_get_root_node, "getRootNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "hasChildNodes", JS_NewCFunction(ctx, &js_elem_has_child_nodes, "hasChildNodes", 0));
    def_prop(doc_obj, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(doc_obj, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(doc_obj, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(doc_obj, "lastElementChild", &js_elem_get_last_elem_child, nullptr);
    def_prop(doc_obj, "childElementCount", &js_elem_get_child_elem_count, nullptr);
    def_prop(doc_obj, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(doc_obj, "parentElement", &js_elem_get_parent_element, nullptr);
    def_prop(doc_obj, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(doc_obj, "children", &js_elem_get_children, nullptr);
    def_prop(doc_obj, "ownerDocument", &js_node_get_owner_document, nullptr);
    def_prop(doc_obj, "URL", &js_doc_get_url, nullptr);
    def_prop(doc_obj, "documentURI", &js_doc_get_url, nullptr);
    def_prop(doc_obj, "contentType", &js_doc_get_content_type, nullptr);
    JS_SetPropertyStr(ctx, doc_obj, "addEventListener", JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, doc_obj, "removeEventListener", JS_NewCFunction(ctx, &js_doc_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, doc_obj, "dispatchEvent", JS_NewCFunction(ctx, &js_doc_dispatch_event, "dispatchEvent", 1));
    def_prop(doc_obj, "title", &js_doc_get_title, &js_doc_set_title);
    def_prop(doc_obj, "defaultView", &js_doc_get_default_view, nullptr);
    def_prop(doc_obj, "documentElement", &js_doc_get_elem, nullptr);
    def_prop(doc_obj, "head", &js_doc_head_single, nullptr);
    def_prop(doc_obj, "body", &js_doc_body_single, nullptr);
    JS_SetPropertyStr(ctx, doc_obj, "_createDoctype", JS_NewCFunction(ctx, &js_doc_create_doctype, "_createDoctype", 3));
    def_prop(doc_obj, "doctype", &js_doc_doctype, nullptr);
    def_prop(doc_obj, "compatMode", &js_doc_compat_mode, nullptr);
    def_prop(doc_obj, "nodeValue", &js_elem_get_data, &js_elem_set_data);
    def_prop(doc_obj, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(doc_obj, "characterSet", &js_doc_charset, nullptr);
    def_prop(doc_obj, "charset", &js_doc_charset, nullptr);
    def_prop(doc_obj, "inputEncoding", &js_doc_charset, nullptr);
    def_prop(doc_obj, "currentScript", &js_doc_current_script, nullptr);
    def_prop(doc_obj, "activeElement", &js_doc_active_element, nullptr);
    def_prop(doc_obj, "cookie", &js_doc_get_cookie, &js_doc_set_cookie);
    JS_SetPropertyStr(ctx, doc_obj, "readyState", JS_NewString(ctx, "complete"));
    JS_SetPropertyStr(ctx, doc_obj, "nodeType", JS_NewInt32(ctx, kDomNodeTypeDocument));
    JS_SetPropertyStr(ctx, doc_obj, "nodeName", JS_NewString(ctx, "#document"));

    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, &js_console_log, "log", 1));
    JS_SetPropertyStr(ctx, console_obj, "warn", JS_NewCFunction(ctx, &js_console_log, "warn", 1));
    JS_SetPropertyStr(ctx, console_obj, "error", JS_NewCFunction(ctx, &js_console_log, "error", 1));

    JSValue perf_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, perf_obj, "now", JS_NewCFunction(ctx, &js_perf_now, "now", 0));

    JSValue wasm_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, wasm_obj, "instantiate", JS_NewCFunction(ctx, &js_wasm_instantiate, "instantiate", 1));

    JS_SetPropertyStr(ctx, global, "_gravitySetStyle", JS_NewCFunction(ctx, &js_native_set_inline_style, "_gravitySetStyle", 4));
    JS_SetPropertyStr(ctx, global, "_gravityHasCssProp", JS_NewCFunction(ctx, &js_native_css_has_prop, "_gravityHasCssProp", 1));
    JS_SetPropertyStr(ctx, global, "_gravityCssSupportsProp", JS_NewCFunction(ctx, &js_native_css_supports_prop, "_gravityCssSupportsProp", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCssSupportsCond", JS_NewCFunction(ctx, &js_native_css_supports_cond, "_gravityCssSupportsCond", 1));
    JS_SetPropertyStr(ctx, global, "_gravityCanonicalizeSelector", JS_NewCFunction(ctx, &js_native_canonicalize_selector, "_gravityCanonicalizeSelector", 2));
    JS_SetPropertyStr(ctx, global, "_gravityNativeReplaceChildren", JS_NewCFunction(ctx, &js_native_replace_children, "_gravityNativeReplaceChildren", 2));
    JS_SetPropertyStr(ctx, global, "_gravityNativeMoveBefore", JS_NewCFunction(ctx, &js_native_move_before, "_gravityNativeMoveBefore", 3));
    JS_SetPropertyStr(ctx, global, "_gravityElProto", JS_DupValue(ctx, proto));
    JS_SetPropertyStr(ctx, global, "_gravityTextEncode", JS_NewCFunction(ctx, &js_text_encode, "_gravityTextEncode", 1));
    JS_SetPropertyStr(ctx, global, "_gravityTextDecode", JS_NewCFunction(ctx, &js_text_decode, "_gravityTextDecode", 2));
    vm->host_doc_obj = JS_DupValue(ctx, doc_obj);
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
    JS_SetPropertyStr(ctx, global, "getComputedStyle", JS_NewCFunction(ctx, &js_get_computed_style, "getComputedStyle", 2));
    JS_SetPropertyStr(ctx, global, "_gravityQueryCS", JS_NewCFunction(ctx, &js_query_computed_style_raw, "_gravityQueryCS", 2));
    JS_SetPropertyStr(ctx, global, "_gravityQueryUaCS", JS_NewCFunction(ctx, &js_query_ua_cs_raw, "_gravityQueryUaCS", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySyncAdoptedSheets", JS_NewCFunction(ctx, &js_sync_adopted_sheets, "_gravitySyncAdoptedSheets", 2));
    JS_SetPropertyStr(ctx, global, "_gravityMarkNodeDirty", JS_NewCFunction(ctx, &js_mark_node_dirty, "_gravityMarkNodeDirty", 1));
    JS_SetPropertyStr(ctx, global, "_gravityStyleEpoch", JS_NewCFunction(ctx, &js_style_epoch, "_gravityStyleEpoch", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySizeKeyword", JS_NewCFunction(ctx, &js_computed_size_keyword, "_gravitySizeKeyword", 2));
    JS_SetPropertyStr(ctx, global, "_gravityRegisterFontBytes", JS_NewCFunction(ctx, &js_native_register_font_bytes, "_gravityRegisterFontBytes", 5));
    JS_SetPropertyStr(ctx, global, "scrollTo", JS_NewCFunction(ctx, &js_scroll_to, "scrollTo", 2));
    JS_SetPropertyStr(ctx, global, "btoa", JS_NewCFunction(ctx, &js_btoa, "btoa", 1));
    JS_SetPropertyStr(ctx, global, "atob", JS_NewCFunction(ctx, &js_atob, "atob", 1));
    JS_SetPropertyStr(ctx, global, "localStorage", make_storage_obj(ctx, false));
    JS_SetPropertyStr(ctx, global, "sessionStorage", make_storage_obj(ctx, true));
    JS_SetPropertyStr(ctx, global, "addEventListener", JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, global, "removeEventListener", JS_NewCFunction(ctx, &js_doc_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, global, "dispatchEvent", JS_NewCFunction(ctx, &js_doc_dispatch_event, "dispatchEvent", 1));
    JSValue url_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, url_proto, "toString", JS_NewCFunction(ctx, &js_url_to_string, "toString", 0));
    JS_SetPropertyStr(ctx, url_proto, "toJSON", JS_NewCFunction(ctx, &js_url_to_string, "toJSON", 0));
    JS_SetPropertyStr(ctx, url_proto, "valueOf", JS_NewCFunction(ctx, &js_url_to_string, "valueOf", 0));
    JS_SetClassProto(ctx, vm->url_class_id, JS_DupValue(ctx, url_proto));
    JSValue url_ctor = JS_NewCFunction2(ctx, &js_url_ctor, "URL", 2, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, url_ctor, url_proto);
    JS_SetPropertyStr(ctx, global, "URL", url_ctor);
    JS_FreeValue(ctx, url_proto);
    JS_SetPropertyStr(ctx, global, "URLSearchParams", JS_NewCFunction2(ctx, &js_params_ctor, "URLSearchParams", 1, JS_CFUNC_constructor, 0));
    JS_SetPropertyStr(ctx, global, "MutationObserver", JS_NewCFunction2(ctx, &js_mo_ctor, "MutationObserver", 1, JS_CFUNC_constructor, 0));
    JSValue ce_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ce_obj, "define", JS_NewCFunction(ctx, &js_custom_elements_define, "define", 3));
    JS_SetPropertyStr(ctx, ce_obj, "get", JS_NewCFunction(ctx, &js_custom_elements_get, "get", 1));
    JS_SetPropertyStr(ctx, ce_obj, "whenDefined", JS_NewCFunction(ctx, &js_custom_elements_when_defined, "whenDefined", 1));
    JS_SetPropertyStr(ctx, ce_obj, "upgrade", JS_NewCFunction(ctx, &js_custom_elements_upgrade, "upgrade", 1));
    JS_SetPropertyStr(ctx, global, "customElements", ce_obj);
    JS_SetPropertyStr(ctx, global, "_gravityAllocCustom", JS_NewCFunction(ctx, &js_custom_el_alloc_for_tag, "_gravityAllocCustom", 1));
    JS_SetPropertyStr(ctx, global, "_gravityNewDocument", JS_NewCFunction(ctx, &js_native_new_document, "_gravityNewDocument", 2));
    auto native_is_xml_name = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1 || JS_IsNull(av[0]) || JS_IsUndefined(av[0])) return JS_FALSE;
        const std::u16string u16 = js_to_u16string(c, av[0]);
        if (has_lone_surrogate_u16(u16)) return JS_FALSE;
        return JS_NewBool(c, is_xml_name_utf8(js_to_std_string(c, av[0])));
    };
    auto native_validate_attr_ns = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        const std::string ns_str = (ac >= 1 && !JS_IsNull(av[0]) && !JS_IsUndefined(av[0])) ? js_to_std_string(c, av[0]) : std::string{};
        const std::string qn = (ac >= 2 && !JS_IsNull(av[1])) ? js_to_std_string(c, av[1]) : std::string{};
        std::string pfx, local;
        JSValue qerr = JS_UNDEFINED;
        if (!validate_qname_and_ns(c, ns_str, qn, &pfx, &local, &qerr, true)) return qerr;
        JSValue out = JS_NewArray(c);
        JS_SetPropertyUint32(c, out, 0U, ns_str.empty() ? JS_NULL : JS_NewStringLen(c, ns_str.data(), ns_str.size()));
        JS_SetPropertyUint32(c, out, 1U, pfx.empty() ? JS_NULL : JS_NewStringLen(c, pfx.data(), pfx.size()));
        JS_SetPropertyUint32(c, out, 2U, JS_NewStringLen(c, local.data(), local.size()));
        return out;
    };
    auto native_sync_fetch = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.fetch_url == nullptr || ac < 2) return JS_NULL;
        const std::string mth = js_to_std_string(c, av[0]);
        const std::string url = js_to_std_string(c, av[1]);
        const std::string body = (ac >= 3 && !JS_IsNull(av[2]) && !JS_IsUndefined(av[2])) ? js_to_std_string(c, av[2]) : std::string{};
        uint16_t status = 0U;
        GravityOwnedBuffer rbuf{};
        const GravityStatus st = v->host.fetch_url(
            url.data(), url.size(), mth.data(), mth.size(),
            body.empty() ? nullptr : reinterpret_cast<const uint8_t*>(body.data()), body.size(),
            &status, v->adapter != nullptr ? v->adapter->allocator : nullptr, &rbuf, v->host.host_ctx);
        JSValue out = JS_NewObject(c);
        JS_SetPropertyStr(c, out, "ok", JS_NewBool(c, st == GRAVITY_OK));
        JS_SetPropertyStr(c, out, "status", JS_NewUint32(c, status));
        JS_SetPropertyStr(c, out, "body",
                          (st == GRAVITY_OK && rbuf.data != nullptr)
                              ? JS_NewStringLen(c, reinterpret_cast<const char*>(rbuf.data), rbuf.length)
                              : JS_NewString(c, ""));
        gravity_owned_buffer_free(&rbuf);
        return out;
    };
    JS_SetPropertyStr(ctx, global, "_gravityIsXmlName", JS_NewCFunction(ctx, native_is_xml_name, "_gravityIsXmlName", 1));
    JS_SetPropertyStr(ctx, global, "_gravityValidateAttrNs", JS_NewCFunction(ctx, native_validate_attr_ns, "_gravityValidateAttrNs", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySyncFetch", JS_NewCFunction(ctx, native_sync_fetch, "_gravitySyncFetch", 3));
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
    auto native_set_media_flags = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        uint32_t fv = 0U, mv = 0U;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID &&
            JS_ToUint32(c, &fv, av[1]) == 0 && JS_ToUint32(c, &mv, av[2]) == 0) {
            gravity_dom_set_media_state_flags(doc, nid, static_cast<uint8_t>(fv), static_cast<uint8_t>(mv));
        }
        return JS_UNDEFINED;
    };
    auto native_iframe_detach = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid =
            (v != nullptr) ? decode_node_opaque(av[0], v->element_class_id) : GRAVITY_NODE_INVALID;
        if (v != nullptr && v->host.notify_iframe_detach != nullptr && nid != GRAVITY_NODE_INVALID) {
            v->host.notify_iframe_detach(nid, v->host.host_ctx);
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

    auto native_set_top_layer = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            gravity_dom_set_top_layer(doc, nid, JS_ToBool(c, av[1]) > 0);
        }
        return JS_UNDEFINED;
    };

    auto native_sync_checked = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            const bool dirty = !(JS_IsNull(av[1]) || JS_IsUndefined(av[1]));
            const bool chk = dirty && (JS_ToBool(c, av[1]) > 0);
            gravity_dom_set_checked_override(doc, nid, dirty, chk);
        }
        return JS_UNDEFINED;
    };

    auto native_sync_indet = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            gravity_dom_set_indeterminate(doc, nid, JS_ToBool(c, av[1]) > 0);
        }
        return JS_UNDEFINED;
    };

    auto native_custom_state = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            int32_t op = 0;
            (void)JS_ToInt32(c, &op, av[2]);
            std::string nm = (!JS_IsNull(av[1]) && !JS_IsUndefined(av[1]))
                                 ? js_to_std_string(c, av[1]) : std::string{};
            gravity_dom_element_update_custom_state(
                doc, nid, nm.data(), nm.size(), static_cast<uint8_t>(op));
        }
        return JS_UNDEFINED;
    };

    auto native_set_popover_open = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            gravity_dom_set_popover_open(doc, nid, JS_ToBool(c, av[1]) > 0);
        }
        return JS_UNDEFINED;
    };

    auto native_clear_focus = [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr) return JS_UNDEFINED;
        GravityDocument* doc = get_host_doc(v);
        if (doc != nullptr) gravity_dom_set_focused_node(doc, GRAVITY_NODE_INVALID);
        if (v->host.set_focus_node != nullptr) {
            v->host.set_focus_node(GRAVITY_NODE_INVALID, v->host.host_ctx);
        }
        return JS_UNDEFINED;
    };

    auto native_set_target_frag = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? get_host_doc(v) : nullptr;
        if (doc != nullptr) {
            std::string f = (ac >= 1 && !JS_IsNull(av[0]) && !JS_IsUndefined(av[0]))
                                ? js_to_std_string(c, av[0]) : std::string{};
            if (!f.empty() && f[0] == '#') f.erase(f.begin());
            gravity_dom_set_target_fragment(doc, f.data(), f.size());
        }
        return JS_UNDEFINED;
    };

    auto native_register_doc_realm = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr) return JS_UNDEFINED;
        GravityDocument* doc = resolve_this_doc(v, av[0]);
        if (doc == nullptr || doc == get_host_doc(v)) return JS_UNDEFINED;
        const uint64_t rid = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc));
        if (rid == 0ULL) return JS_UNDEFINED;
        v->doc_default_realm_id[doc] = rid;
        if (auto it = v->realm_wins_by_id.find(rid); it != v->realm_wins_by_id.end()) {
            JS_FreeValue(c, it->second);
        }
        v->realm_wins_by_id[rid] = JS_DupValue(c, av[1]);
        return JS_UNDEFINED;
    };

    auto native_ce_define_in_doc = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? resolve_this_doc(v, av[0]) : nullptr;
        if (doc == nullptr) return JS_UNDEFINED;
        return ce_define_in_doc(v, c, doc, doc_realm_id(v, doc), ac - 1, av + 1);
    };

    auto native_ce_get_in_doc = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? resolve_this_doc(v, av[0]) : nullptr;
        if (doc == nullptr) return JS_UNDEFINED;
        return ce_get_in_doc(v, c, doc_realm_id(v, doc), ac - 1, av + 1);
    };

    auto native_ce_when_defined_in_doc = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? resolve_this_doc(v, av[0]) : nullptr;
        if (doc == nullptr) return JS_UNDEFINED;
        return ce_when_defined_in_doc(v, c, doc_realm_id(v, doc), ac - 1, av + 1);
    };

    auto native_ce_upgrade_in_doc = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* target_doc = (v != nullptr) ? resolve_this_doc(v, av[0]) : nullptr;
        GravityDocument* ndoc = nullptr;
        const GravityNodeId root = (v != nullptr) ? resolve_doc_node(v, av[1], &ndoc) : GRAVITY_NODE_INVALID;
        if (target_doc != nullptr && ndoc == target_doc && root != GRAVITY_NODE_INVALID) {
            upgrade_subtree_custom(v, target_doc, root);
        }
        return JS_UNDEFINED;
    };

    auto native_copy_doc_realm = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr) return JS_UNDEFINED;
        GravityDocument* dst_doc = resolve_this_doc(v, av[0]);
        GravityDocument* src_doc = resolve_this_doc(v, av[1]);
        if (dst_doc == nullptr || src_doc == nullptr || dst_doc == get_host_doc(v)) return JS_UNDEFINED;
        const uint64_t rid = doc_realm_id(v, src_doc);
        if (rid == 0ULL) return JS_UNDEFINED;
        v->doc_default_realm_id[dst_doc] = rid;
        const size_t n = gravity_document_node_count(dst_doc);
        for (size_t i = 1U; i <= n; ++i) {
            v->node_creation_realm_id[doc_node_key(dst_doc, static_cast<GravityNodeId>(i))] = rid;
        }
        return JS_UNDEFINED;
    };

    auto native_get_form_owner = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NULL;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        std::shared_ptr<DetachedDocRc> rc;
        const GravityNodeId node = (v != nullptr) ? resolve_doc_node(v, av[0], &doc, &rc) : GRAVITY_NODE_INVALID;
        if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
        const GravityNodeId f = find_form_owner_for_elem(doc, node, true);
        return (f != GRAVITY_NODE_INVALID) ? make_doc_node_js(c, doc, rc, f) : JS_NULL;
    };
    auto native_shadow_is_manual = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_FALSE;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId sr = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        return JS_NewBool(c, doc != nullptr && sr != GRAVITY_NODE_INVALID &&
                                 gravity_dom_shadow_is_manual_slotting(doc, sr));
    };
    auto native_slot_assign = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2 || !JS_IsArray(av[1])) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId slot_el = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc == nullptr || slot_el == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
        JSValue len_v = JS_GetPropertyStr(c, av[1], "length");
        uint32_t cnt = 0U;
        (void)JS_ToUint32(c, &cnt, len_v);
        JS_FreeValue(c, len_v);
        std::vector<GravityNodeId> nodes;
        nodes.reserve(cnt);
        for (uint32_t i = 0U; i < cnt; ++i) {
            JSValue item = JS_GetPropertyUint32(c, av[1], i);
            GravityDocument* idoc = nullptr;
            const GravityNodeId nid = resolve_doc_node(v, item, &idoc);
            JS_FreeValue(c, item);
            if (idoc == doc && nid != GRAVITY_NODE_INVALID) nodes.push_back(nid);
        }
        (void)gravity_dom_slot_assign_nodes(doc, slot_el, nodes.empty() ? nullptr : nodes.data(), nodes.size());
        return JS_UNDEFINED;
    };

    auto native_hit_test = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_NULL;
        QuickJsVmState* v = vm_from_ctx(c);
        double x_px = 0.0;
        double y_px = 0.0;
        if (v == nullptr || v->host.hit_test == nullptr ||
            JS_ToFloat64(c, &x_px, av[0]) != 0 || JS_ToFloat64(c, &y_px, av[1]) != 0 ||
            !std::isfinite(x_px) || !std::isfinite(y_px)) {
            return JS_NULL;
        }
        const GravityNodeId hit = v->host.hit_test(x_px, y_px, v->host.host_ctx);
        return (hit != GRAVITY_NODE_INVALID) ? make_element_js(c, hit) : JS_NULL;
    };

    JS_SetPropertyStr(ctx, global, "_gravityShadowIsManual", JS_NewCFunction(ctx, native_shadow_is_manual, "_gravityShadowIsManual", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySlotAssign", JS_NewCFunction(ctx, native_slot_assign, "_gravitySlotAssign", 2));
    JS_SetPropertyStr(ctx, global, "_gravityNodeRect", JS_NewCFunction(ctx, native_node_rect, "_gravityNodeRect", 1));
    JS_SetPropertyStr(ctx, global, "_gravityHitTest", JS_NewCFunction(ctx, native_hit_test, "_gravityHitTest", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCopyDocRealm", JS_NewCFunction(ctx, native_copy_doc_realm, "_gravityCopyDocRealm", 2));
    JS_SetPropertyStr(ctx, global, "_gravityGetFormOwner", JS_NewCFunction(ctx, native_get_form_owner, "_gravityGetFormOwner", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySetTopLayer", JS_NewCFunction(ctx, native_set_top_layer, "_gravitySetTopLayer", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySyncChecked", JS_NewCFunction(ctx, native_sync_checked, "_gravitySyncChecked", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySyncIndet", JS_NewCFunction(ctx, native_sync_indet, "_gravitySyncIndet", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCustomState", JS_NewCFunction(ctx, native_custom_state, "_gravityCustomState", 3));
    JS_SetPropertyStr(ctx, global, "_gravitySetPopoverOpen", JS_NewCFunction(ctx, native_set_popover_open, "_gravitySetPopoverOpen", 2));
    auto native_raw_active = [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? get_host_doc(v) : nullptr;
        const GravityNodeId raw = raw_active_node(v, doc);
        return (raw != GRAVITY_NODE_INVALID) ? make_element_js(c, raw) : JS_NULL;
    };
    JS_SetPropertyStr(ctx, global, "_gravityRawActiveElement",
                      JS_NewCFunction(ctx, native_raw_active, "_gravityRawActiveElement", 0));

    JS_SetPropertyStr(ctx, global, "_gravityClearFocus", JS_NewCFunction(ctx, native_clear_focus, "_gravityClearFocus", 0));
    JS_SetPropertyStr(ctx, global, "_gravitySetTargetFrag", JS_NewCFunction(ctx, native_set_target_frag, "_gravitySetTargetFrag", 1));
    JS_SetPropertyStr(ctx, global, "_gravityRegisterDocRealm", JS_NewCFunction(ctx, native_register_doc_realm, "_gravityRegisterDocRealm", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCeDefineInDoc", JS_NewCFunction(ctx, native_ce_define_in_doc, "_gravityCeDefineInDoc", 4));
    JS_SetPropertyStr(ctx, global, "_gravityCeGetInDoc", JS_NewCFunction(ctx, native_ce_get_in_doc, "_gravityCeGetInDoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCeWhenDefinedInDoc", JS_NewCFunction(ctx, native_ce_when_defined_in_doc, "_gravityCeWhenDefinedInDoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCeUpgradeInDoc", JS_NewCFunction(ctx, native_ce_upgrade_in_doc, "_gravityCeUpgradeInDoc", 2));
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
    JS_SetPropertyStr(ctx, global, "_gravityNotifyIframeDetach", JS_NewCFunction(ctx, native_iframe_detach, "_gravityNotifyIframeDetach", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySetMediaFlags", JS_NewCFunction(ctx, native_set_media_flags, "_gravitySetMediaFlags", 3));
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
    static constexpr std::string_view kBootPart1Js =
        "(function(ep, ddProto, setS, te, td){\n"
        "  const toKebab = k => { const s = String(k); return s.startsWith('--') ? s : s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()); };\n"
        "  const LEG_CSS_ALIAS = { '-webkit-align-content':'align-content','-webkit-align-items':'align-items','-webkit-align-self':'align-self','-webkit-animation-delay':'animation-delay','-webkit-flex':'flex','-webkit-flex-basis':'flex-basis','-webkit-flex-direction':'flex-direction','-webkit-flex-flow':'flex-flow','-webkit-flex-grow':'flex-grow','-webkit-flex-shrink':'flex-shrink','-webkit-flex-wrap':'flex-wrap','-webkit-justify-content':'justify-content','-webkit-order':'order','grid-column-gap':'column-gap','grid-row-gap':'row-gap','grid-gap':'gap' };\n"
        "  const canonCssProp = p => { const pk = toKebab(p).toLowerCase(); if (LEG_CSS_ALIAS[pk]) return LEG_CSS_ALIAS[pk]; if (pk.startsWith('webkit-') && LEG_CSS_ALIAS['-' + pk]) return LEG_CSS_ALIAS['-' + pk]; return pk; };\n"
        "  const camelCache = new Map();\n"
        "  const kebabProp = p => { const s = String(p); if (s.startsWith('--')) return s; let c = camelCache.get(s); if (c === undefined) { c = s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()); camelCache.set(s, c); } return c; };\n"
        "  globalThis._gravityMakeCS = function(rawCss, targetEl, pseudoElt) {\n"
        "    const pseudoStr = (pseudoElt === null || pseudoElt === undefined) ? '' : String(pseudoElt);\n"
        "    let curRaw = String(rawCss || '');\n"
        "    let curEpoch = (targetEl && globalThis._gravityStyleEpoch) ? globalThis._gravityStyleEpoch(targetEl) : 0;\n"
        "    let map = null, keys = null;\n"
        "    const ensure = () => {\n"
        "      const hasDynAnim = !pseudoStr && targetEl && globalThis._gravityHasAnimOverlay && globalThis._gravityHasAnimOverlay(targetEl);\n"
        "      if (targetEl && globalThis._gravityStyleEpoch && globalThis._gravityQueryCS && !globalThis._gravityInLiveCsQuery) {\n"
        "        const eNow = globalThis._gravityStyleEpoch(targetEl);\n"
        "        if (eNow !== curEpoch) {\n"
        "          globalThis._gravityInLiveCsQuery = true;\n"
        "          try { curRaw = String(globalThis._gravityQueryCS(targetEl, pseudoStr) || ''); } finally { globalThis._gravityInLiveCsQuery = false; }\n"
        "          curEpoch = eNow;\n"
        "          map = null;\n"
        "        }\n"
        "      }\n"
        "      if (map && !(hasDynAnim && !globalThis._gravitySkipOverlay)) return;\n"
        "      map = new Map(); keys = [];\n"
        "      const parts = curRaw.split(';');\n"
        "      for (let i = 0; i < parts.length; i++) {\n"
        "        const part = parts[i]; const col = part.indexOf(':'); if (col < 0) continue;\n"
        "        const k = part.slice(0, col).trim(); if (!k) continue;\n"
        "        const rawV = part.slice(col + 1);\n"
        "        const v = k.startsWith('--') ? (rawV.startsWith(' ') ? rawV.slice(1) : rawV) : rawV.trim();\n"
        "        if (!map.has(k)) keys.push(k);\n"
        "        map.set(k, v);\n"
        "      }\n"
        "      if (!pseudoStr && targetEl && globalThis._gravityOverlayCS && !globalThis._gravitySkipOverlay) globalThis._gravityOverlayCS(targetEl, map, keys);\n"
        "    };\n"
        "    const gpv = k => { const raw = kebabProp(k).toLowerCase(); const pk = LEG_CSS_ALIAS[raw] || (raw.startsWith('webkit-') && LEG_CSS_ALIAS['-' + raw]) || raw; if (targetEl && targetEl.nodeType === 1 && !targetEl.isConnected && (pk === 'grid' || pk.startsWith('grid-template'))) return ''; ensure(); return map.has(pk) ? map.get(pk) : ''; };\n"
        "    return new Proxy({}, {\n"
        "      get(_, p) {\n"
        "        if (p === Symbol.iterator) return function*(){ ensure(); for(let i=0;i<keys.length;i++) yield keys[i]; };\n"
        "        if (typeof p === 'symbol') return undefined;\n"
        "        if (p === 'getPropertyValue') return gpv;\n"
        "        if (p === 'getPropertyPriority') return () => '';\n"
        "        if (p === 'cssText') { ensure(); return curRaw; }\n"
        "        if (p === 'length') { ensure(); return keys.length; }\n"
        "        if (p === 'item') return idx => { ensure(); const i = idx | 0; return (i >= 0 && i < keys.length) ? keys[i] : ''; };\n"
        "        if (p === 'setProperty' || p === 'removeProperty') return () => { throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError'); };\n"
        "        return gpv(p);\n"
        "      },\n"
        "      has(_, p) { if (typeof p === 'symbol') return false; if (p === 'cssText' || p === 'length' || p === 'item' || p === 'getPropertyValue' || p === 'getPropertyPriority') return true; ensure(); const raw = kebabProp(p).toLowerCase(); const pk = LEG_CSS_ALIAS[raw] || (raw.startsWith('webkit-') && LEG_CSS_ALIAS['-' + raw]) || raw; return map.has(pk); },\n"
        "      ownKeys() { ensure(); return keys.slice(); },\n"
        "      getOwnPropertyDescriptor(_, p) { ensure(); const raw = kebabProp(p).toLowerCase(); const pk = LEG_CSS_ALIAS[raw] || (raw.startsWith('webkit-') && LEG_CSS_ALIAS['-' + raw]) || raw; if (map.has(pk)) return { value: map.get(pk), writable: false, enumerable: true, configurable: true }; return undefined; }\n"
        "    });\n"
        "  };\n"
        "  const DOM_CODES = { IndexSizeError:1, INDEX_SIZE_ERR:1, DOMStringSizeError:2, DOMSTRING_SIZE_ERR:2, HierarchyRequestError:3, HIERARCHY_REQUEST_ERR:3, WrongDocumentError:4, WRONG_DOCUMENT_ERR:4, InvalidCharacterError:5, INVALID_CHARACTER_ERR:5, NoDataAllowedError:6, NO_DATA_ALLOWED_ERR:6, NoModificationAllowedError:7, NO_MODIFICATION_ALLOWED_ERR:7, NotFoundError:8, NOT_FOUND_ERR:8, NotSupportedError:9, NOT_SUPPORTED_ERR:9, InUseAttributeError:10, INUSE_ATTRIBUTE_ERR:10, InvalidStateError:11, INVALID_STATE_ERR:11, SyntaxError:12, SYNTAX_ERR:12, InvalidModificationError:13, INVALID_MODIFICATION_ERR:13, NamespaceError:14, NAMESPACE_ERR:14, InvalidAccessError:15, INVALID_ACCESS_ERR:15, ValidationError:16, VALIDATION_ERR:16, TypeMismatchError:17, TYPE_MISMATCH_ERR:17, SecurityError:18, SECURITY_ERR:18, NetworkError:19, NETWORK_ERR:19, AbortError:20, ABORT_ERR:20, URLMismatchError:21, URL_MISMATCH_ERR:21, QuotaExceededError:22, QUOTA_EXCEEDED_ERR:22, TimeoutError:23, TIMEOUT_ERR:23, InvalidNodeTypeError:24, INVALID_NODE_TYPE_ERR:24, DataCloneError:25, DATA_CLONE_ERR:25 };\n"
        "  const DOM_LEG = { INDEX_SIZE_ERR:1, DOMSTRING_SIZE_ERR:2, HIERARCHY_REQUEST_ERR:3, WRONG_DOCUMENT_ERR:4, INVALID_CHARACTER_ERR:5, NO_DATA_ALLOWED_ERR:6, NO_MODIFICATION_ALLOWED_ERR:7, NOT_FOUND_ERR:8, NOT_SUPPORTED_ERR:9, INUSE_ATTRIBUTE_ERR:10, INVALID_STATE_ERR:11, SYNTAX_ERR:12, INVALID_MODIFICATION_ERR:13, NAMESPACE_ERR:14, INVALID_ACCESS_ERR:15, VALIDATION_ERR:16, TYPE_MISMATCH_ERR:17, SECURITY_ERR:18, NETWORK_ERR:19, ABORT_ERR:20, URL_MISMATCH_ERR:21, QUOTA_EXCEEDED_ERR:22, TIMEOUT_ERR:23, INVALID_NODE_TYPE_ERR:24, DATA_CLONE_ERR:25 };\n"
        "  class DOMException extends Error {\n"
        "    constructor(msg='', name='Error'){ super(String(msg)); this.name=String(name); this.message=String(msg); this.code=DOM_CODES[this.name]||0; }\n"
        "  }\n"
        "  Object.assign(DOMException, DOM_LEG); Object.assign(DOMException.prototype, DOM_LEG);\n"
        "  globalThis.DOMException = DOMException;\n"
        "  class Blob {\n"
        "    constructor(parts=[], opts={}){ this.type=String((opts&&opts.type)||''); const chunks=[]; const enc=new TextEncoder(); for(const p of (parts||[])){ if(p instanceof Uint8Array) chunks.push(p); else if(p instanceof ArrayBuffer) chunks.push(new Uint8Array(p)); else chunks.push(enc.encode(String(p))); } let tot=0; for(const c of chunks) tot+=c.length; this._bytes=new Uint8Array(tot); let o=0; for(const c of chunks){ this._bytes.set(c, o); o+=c.length; } }\n"
        "    get size(){ return this._bytes.length; }\n"
        "    text(){ return Promise.resolve(new TextDecoder('utf-8').decode(this._bytes)); }\n"
        "    arrayBuffer(){ return Promise.resolve(this._bytes.buffer.slice(0)); }\n"
        "  }\n"
        "  globalThis.Blob = Blob;\n"
        "  if (globalThis.URL) {\n"
        "    const objUrls = new Map(); let nextBlobId = 1;\n"
        "    globalThis.URL.createObjectURL = b => { let s=''; if(b&&b._bytes){ for(let i=0;i<b._bytes.length;i++) s+=String.fromCharCode(b._bytes[i]); } const u='data:'+(b&&b.type?b.type:'application/octet-stream')+';base64,'+btoa(s); const k='blob:https://wpt.test/'+(nextBlobId++); objUrls.set(k, u); return k; };\n"
        "    globalThis.URL.revokeObjectURL = k => objUrls.delete(String(k));\n"
        "  }\n"
        "  if (globalThis.URL && globalThis.URL.prototype) {\n"
        "    Object.defineProperty(globalThis.URL.prototype, Symbol.toPrimitive, { value(){ return String(this.href || ''); }, configurable: true });\n"
        "  }\n"
        "  const stripImp = v => { const m = String(v).match(/^(.*?)!important\\s*$/i); return m ? [m[1].trim(), 'important'] : [String(v), '']; };\n"
        "  const parseDeclsMap = s => {\n"
        "    const m = new Map(), pr = new Map(); const parts = String(s||'').split(';');\n"
        "    for (const part of parts) { const c = part.indexOf(':'); if (c < 0) continue; const rawK = part.slice(0,c).trim().toLowerCase(); const k = rawK.startsWith('--') ? rawK : (LEG_CSS_ALIAS[rawK] || rawK); const [v, p] = stripImp(part.slice(c+1).trim()); if (k) { m.set(k, v); pr.set(k, p); } }\n"
        "    return [m, pr];\n"
        "  };\n"
        "  globalThis._gravityParseDeclsMap = parseDeclsMap;\n"
        "  const splitSlash = v => { const out=[]; let d=0, q=0, cur=''; for(let i=0;i<v.length;i++){ const ch=v[i]; if(q){ cur+=ch; if(ch===q&&v[i-1]!=='\\\\') q=0; } else if(ch==='\"'||ch==='\\''){ q=ch; cur+=ch; } else if(ch==='('||ch==='['){ d++; cur+=ch; } else if((ch===')'||ch===']')&&d>0){ d--; cur+=ch; } else if(ch==='/'&&d===0){ out.push(cur.trim()); cur=''; } else cur+=ch; } out.push(cur.trim()); return out; };\n"
        "  const isGridIdentOnly = v => { if (!v || v === 'auto') return false; const u = v.replace(/\\\\[0-9a-fA-F]{1,6}\\s?/g, 'x').replace(/\\\\./g, 'x'); return !/^(?:\\+|\\.|\\d|-\\d|-\\.)/.test(u) && !/^span(?:\\s|$)/i.test(u) && !/[\\s(]/.test(u); };\n"
        "  const canonGridSide = v => { const t = v ? v.replace(/\\s+/g,' ').trim() : 'auto'; const m = t.match(/^span\\s+1\\s+(.+)$/i); return (m && isGridIdentOnly(m[1])) ? ('span ' + m[1]) : t; };\n"
        "  const canonGridPair = (a, b) => {\n"
        "    a = canonGridSide(a); b = canonGridSide(b);\n"
        "    if (b === 'auto' && !isGridIdentOnly(a)) return a;\n"
        "    if (isGridIdentOnly(a) && a === b) return a;\n"
        "    return a + ' / ' + b;\n"
        "  };\n"
        "  const canonGridArea = (rs, cs, re, ce) => {\n"
        "    rs=canonGridSide(rs); cs=canonGridSide(cs); re=canonGridSide(re); ce=canonGridSide(ce);\n"
        "    const ceDup = (ce === cs && isGridIdentOnly(cs)) || (!isGridIdentOnly(cs) && ce === 'auto');\n"
        "    const reDup = (re === rs && isGridIdentOnly(rs)) || (!isGridIdentOnly(rs) && re === 'auto');\n"
        "    const csDup = (cs === rs && isGridIdentOnly(rs)) || (!isGridIdentOnly(rs) && cs === 'auto');\n"
        "    if (ceDup && reDup && csDup) return rs;\n"
        "    if (ceDup && reDup) return rs + ' / ' + cs;\n"
        "    if (ceDup) return rs + ' / ' + cs + ' / ' + re;\n"
        "    return rs + ' / ' + cs + ' / ' + re + ' / ' + ce;\n"
        "  };\n"
        "  const _gridToks = s => {\n"
        "    const out = []; const str = String(s || ''); let i = 0;\n"
        "    while (i < str.length) {\n"
        "      while (i < str.length && /\\s/.test(str[i])) i++;\n"
        "      if (i >= str.length) break;\n"
        "      const ch = str[i];\n"
        "      if (ch === '/') { out.push({ t: 'slash', v: '/' }); i++; continue; }\n"
        "      if (ch === '[') { const j = str.indexOf(']', i + 1); if (j < 0) return null; out.push({ t: 'names', v: str.slice(i + 1, j).trim() }); i = j + 1; continue; }\n"
        "      if (ch === ']') return null;\n"
        "      if (ch === '\"' || ch === \"'\") {\n"
        "        const q = ch; let j = i + 1, val = '';\n"
        "        while (j < str.length && str[j] !== q) { if (str[j] === '\\\\' && j + 1 < str.length) { val += str[j + 1]; j += 2; } else { val += str[j++]; } }\n"
        "        if (j >= str.length) return null;\n"
        "        out.push({ t: 'str', v: val }); i = j + 1; continue;\n"
        "      }\n"
        "      let start = i, d = 0;\n"
        "      while (i < str.length && (d > 0 || (!/[\\s\\/\\[\\]\"']/.test(str[i])))) {\n"
        "        if (str[i] === '(') d++; else if (str[i] === ')') { if (d === 0) return null; d--; }\n"
        "        i++;\n"
        "      }\n"
        "      if (d !== 0 || i === start) return null;\n"
        "      out.push({ t: 'word', v: str.slice(start, i) });\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _gridCleanNames = raw => {\n"
        "    const s = String(raw || '').trim();\n"
        "    if (!s) return { ok: true, names: [] };\n"
        "    const ps = s.split(/\\s+/);\n"
        "    for (const p of ps) { const lw = p.toLowerCase(); if (!/^[a-zA-Z_-][a-zA-Z0-9_-]*$/.test(p) || lw === 'span' || lw === 'auto' || lw === 'default' || lw === 'initial' || lw === 'inherit' || lw === 'unset' || lw === 'revert' || lw === 'revert-layer' || lw === 'revert-rule') return { ok: false, names: [] }; }\n"
        "    return { ok: true, names: ps };\n"
        "  };\n"
        "  const _gridNormZero = v => String(v || '').trim() === '0' ? '0px' : String(v || '').trim();\n"
        "  const _gridIsDim = (v, unitRe, nonNeg) => {\n"
        "    const s = String(v || '').trim();\n"
        "    if (s === '0') return true;\n"
        "    const m = s.match(new RegExp('^([+-]?\\\\d*\\\\.?\\\\d+(?:e[+-]?\\\\d+)?)(' + unitRe + ')$', 'i'));\n"
        "    if (!m) return false;\n"
        "    const n = parseFloat(m[1]);\n"
        "    return Number.isFinite(n) && (!nonNeg || n >= 0);\n"
        "  };\n"
        "  const _GRID_LEN_U = 'px|em|rem|ex|rex|cap|rcap|ch|rch|ic|ric|lh|rlh|vw|vh|vi|vb|vmin|vmax|svw|svh|lvw|lvh|dvw|dvh|cqw|cqh|cqi|cqb|cqmin|cqmax|cm|mm|q|in|pc|pt|%';\n"
        "  const _gridIsLenPct = v => _gridIsDim(v, _GRID_LEN_U, true) || /^(?:calc|min|max|clamp)\\(/i.test(String(v || '').trim());\n"
        "  const _gridIsFlex = v => _gridIsDim(v, 'fr', true);\n"
        "  const _gridIsInflex = v => { const l = String(v || '').trim().toLowerCase(); return l === 'auto' || l === 'min-content' || l === 'max-content' || _gridIsLenPct(v); };\n"
        "  const _gridIsBreadth = v => _gridIsInflex(v) || _gridIsFlex(v);\n"
        "  const _gridIsFixedBreadth = v => _gridIsLenPct(v);\n"
        "  const _gridSplitFnArgs = (s, fn) => {\n"
        "    const st = String(s || '').trim(); const low = st.toLowerCase();\n"
        "    if (!low.startsWith(fn + '(') || !st.endsWith(')')) return null;\n"
        "    const inner = st.slice(fn.length + 1, -1); const out = []; let d = 0, st0 = 0;\n"
        "    for (let i = 0; i < inner.length; i++) { if (inner[i] === '(') d++; else if (inner[i] === ')') { if (d === 0) return null; d--; } else if (inner[i] === ',' && d === 0) { out.push(inner.slice(st0, i).trim()); st0 = i + 1; } }\n"
        "    if (d !== 0) return null;\n"
        "    out.push(inner.slice(st0).trim());\n"
        "    return out;\n"
        "  };\n"
        "  const _gridCanonTrackSize = raw => {\n"
        "    const s = String(raw || '').trim(); const low = s.toLowerCase();\n"
        "    if (low === 'auto' || low === 'min-content' || low === 'max-content') return { v: low, fixed: false, autoIntr: true };\n"
        "    if (_gridIsLenPct(s)) return { v: _gridNormZero(s), fixed: true, autoIntr: false };\n"
        "    if (_gridIsFlex(s)) return { v: s, fixed: false, autoIntr: false };\n"
        "    const mm = _gridSplitFnArgs(s, 'minmax');\n"
        "    if (mm && mm.length === 2 && _gridIsInflex(mm[0]) && _gridIsBreadth(mm[1])) {\n"
        "      const f0 = _gridIsFixedBreadth(mm[0]), f1 = _gridIsFixedBreadth(mm[1]);\n"
        "      const isIntr = x => { const lx = String(x || '').trim().toLowerCase(); return lx === 'auto' || lx === 'min-content' || lx === 'max-content'; };\n"
        "      return { v: 'minmax(' + _gridNormZero(mm[0]) + ', ' + _gridNormZero(mm[1]) + ')', fixed: (f0 || f1), autoIntr: (isIntr(mm[0]) && isIntr(mm[1])) };\n"
        "    }\n"
        "    const fc = _gridSplitFnArgs(s, 'fit-content');\n"
        "    if (fc && fc.length === 1 && _gridIsLenPct(fc[0])) return { v: 'fit-content(' + _gridNormZero(fc[0]) + ')', fixed: false, autoIntr: true };\n"
        "    return null;\n"
        "  };\n"
        "  const _gridParseTrackList = (raw, allowAutoRep = true, allowRep = true) => {\n"
        "    const s = String(raw || '').trim(); if (!s) return null;\n"
        "    if (s.toLowerCase() === 'none') return 'none';\n"
        "    const toks = _gridToks(s); if (!toks || !toks.length) return null;\n"
        "    if (toks.some(t => t.t === 'slash' || t.t === 'str')) return null;\n"
        "    if (toks[0].t === 'word' && toks[0].v.toLowerCase() === 'subgrid') {\n"
        "      const sp = ['subgrid']; let seenAF = false;\n"
        "      for (let i = 1; i < toks.length; i++) {\n"
        "        const tk = toks[i];\n"
        "        if (tk.t === 'names') { const nm = _gridCleanNames(tk.v); if (!nm.ok) return null; sp.push('[' + nm.names.join(' ') + ']'); continue; }\n"
        "        const rp = _gridSplitFnArgs(tk.v, 'repeat');\n"
        "        if (!rp || rp.length !== 2) return null;\n"
        "        const cs = rp[0].toLowerCase();\n"
        "        if (cs === 'auto-fill') { if (seenAF) return null; seenAF = true; }\n"
        "        else if (!/^\\d+$/.test(cs) || parseInt(cs, 10) < 1) return null;\n"
        "        const st = _gridToks(rp[1]); if (!st || !st.length) return null;\n"
        "        const rParts = [];\n"
        "        for (const sk of st) { if (sk.t !== 'names') return null; const nm = _gridCleanNames(sk.v); if (!nm.ok) return null; rParts.push('[' + nm.names.join(' ') + ']'); }\n"
        "        sp.push('repeat(' + cs + ', ' + rParts.join(' ') + ')');\n"
        "      }\n"
        "      return sp.join(' ');\n"
        "    }\n"
        "    let sawAutoRep = false, allFixed = true, sawTrack = false;\n"
        "    const parts = []; let prevNames = false;\n"
        "    for (let i = 0; i < toks.length; i++) {\n"
        "      const tk = toks[i];\n"
        "      if (tk.t === 'names') {\n"
        "        if (prevNames) return null;\n"
        "        const nm = _gridCleanNames(tk.v); if (!nm.ok) return null;\n"
        "        prevNames = true;\n"
        "        if (nm.names.length > 0) parts.push('[' + nm.names.join(' ') + ']');\n"
        "        continue;\n"
        "      }\n"
        "      prevNames = false;\n"
        "      const rp = _gridSplitFnArgs(tk.v, 'repeat');\n"
        "      if (rp) {\n"
        "        if (!allowRep || rp.length !== 2) return null;\n"
        "        const cStr = rp[0].toLowerCase();\n"
        "        const isAuto = (cStr === 'auto-fill' || cStr === 'auto-fit');\n"
        "        if (isAuto) { if (!allowAutoRep || sawAutoRep) return null; sawAutoRep = true; }\n"
        "        else if (/^(calc|min|max|clamp|round|mod|rem|abs|sign|pow|sqrt|hypot|log|exp|sin|cos|tan|asin|acos|atan|atan2|progress|sibling-index|sibling-count)\\(/.test(cStr)) { /* math count validated by engine */ }\n"
        "        else if (!/^\\d+$/.test(cStr) || parseInt(cStr, 10) < 1) return null;\n"
        "        const subToks = _gridToks(rp[1]); if (!subToks || !subToks.length) return null;\n"
        "        const sp = []; let sPrev = false, sTrack = false, sFixed = true;\n"
        "        for (let k = 0; k < subToks.length; k++) {\n"
        "          const sk = subToks[k];\n"
        "          if (sk.t === 'names') { if (sPrev) return null; const nm = _gridCleanNames(sk.v); if (!nm.ok) return null; sPrev = true; if (nm.names.length > 0) sp.push('[' + nm.names.join(' ') + ']'); continue; }\n"
        "          if (sk.t !== 'word') return null;\n"
        "          sPrev = false;\n"
        "          const ts = _gridCanonTrackSize(sk.v); if (!ts) return null;\n"
        "          if (isAuto && !ts.fixed && !ts.autoIntr) return null;\n"
        "          if (!ts.fixed) sFixed = false;\n"
        "          sp.push(ts.v); sTrack = true;\n"
        "        }\n"
        "        if (!sTrack) return null;\n"
        "        if (!isAuto && !sFixed) allFixed = false;\n"
        "        parts.push('repeat(' + cStr + ', ' + sp.join(' ') + ')');\n"
        "        sawTrack = true;\n"
        "      } else {\n"
        "        const ts = _gridCanonTrackSize(tk.v); if (!ts) return null;\n"
        "        if (!ts.fixed) allFixed = false;\n"
        "        parts.push(ts.v); sawTrack = true;\n"
        "      }\n"
        "    }\n"
        "    if (!sawTrack) return null;\n"
        "    if (sawAutoRep && !allFixed) return null;\n"
        "    return parts.join(' ');\n"
        "  };\n"
        "  const _gridNormAreas = toks => {\n"
        "    if (!toks || !toks.length) return null;\n"
        "    const rows = []; let cols = -1;\n"
        "    for (const tk of toks) {\n"
        "      if (tk.t !== 'str') return null;\n"
        "      const cells = tk.v.trim().split(/\\s+/).filter(Boolean);\n"
        "      if (!cells.length) return null;\n"
        "      if (cols < 0) cols = cells.length; else if (cells.length !== cols) return null;\n"
        "      rows.push('\"' + cells.join(' ') + '\"');\n"
        "    }\n"
        "    return rows.join(' ');\n"
        "  };\n"
        "  const _gridParseAreasRows = toks => {\n"
        "    if (!toks || !toks.length) return null;\n"
        "    const areas = []; const rParts = []; let pendNames = []; let cols = -1; let i = 0;\n"
        "    const flushNames = () => { if (pendNames.length > 0) { rParts.push('[' + pendNames.join(' ') + ']'); pendNames = []; } };\n"
        "    while (i < toks.length) {\n"
        "      if (toks[i].t === 'names') {\n"
        "        const nm = _gridCleanNames(toks[i].v); if (!nm.ok) return null;\n"
        "        if (nm.names.length > 0) pendNames.push(...nm.names);\n"
        "        i++;\n"
        "      }\n"
        "      if (i >= toks.length || toks[i].t !== 'str') return null;\n"
        "      const cells = toks[i].v.trim().split(/\\s+/).filter(Boolean);\n"
        "      if (!cells.length) return null;\n"
        "      if (cols < 0) cols = cells.length; else if (cells.length !== cols) return null;\n"
        "      areas.push('\"' + cells.join(' ') + '\"'); i++;\n"
        "      let sz = 'auto';\n"
        "      if (i < toks.length && toks[i].t === 'word') {\n"
        "        const ts = _gridCanonTrackSize(toks[i].v); if (!ts) return null;\n"
        "        sz = ts.v; i++;\n"
        "      }\n"
        "      flushNames(); rParts.push(sz);\n"
        "      if (i < toks.length && toks[i].t === 'names') {\n"
        "        const nm = _gridCleanNames(toks[i].v); if (!nm.ok) return null;\n"
        "        if (nm.names.length > 0) pendNames.push(...nm.names);\n"
        "        i++;\n"
        "      }\n"
        "    }\n"
        "    if (!areas.length) return null;\n"
        "    flushNames();\n"
        "    return { gtr: rParts.join(' '), gta: areas.join(' ') };\n"
        "  };\n"
        "  const _gridParseTemplate = raw => {\n"
        "    const s = String(raw || '').trim(); if (!s) return null;\n"
        "    if (s.toLowerCase() === 'none') return { gtr: 'none', gtc: 'none', gta: 'none' };\n"
        "    const toks = _gridToks(s); if (!toks || !toks.length) return null;\n"
        "    const slIdx = []; for (let i = 0; i < toks.length; i++) if (toks[i].t === 'slash') slIdx.push(i);\n"
        "    if (slIdx.length > 1) return null;\n"
        "    if (slIdx.length === 1) {\n"
        "      const lhs = toks.slice(0, slIdx[0]), rhs = toks.slice(slIdx[0] + 1);\n"
        "      if (!lhs.length || !rhs.length) return null;\n"
        "      if (lhs.some(t => t.t === 'str')) {\n"
        "        if (rhs.some(t => t.t === 'str')) return null;\n"
        "        const ar = _gridParseAreasRows(lhs); if (!ar) return null;\n"
        "        const rhsStr = rhs.map(t => t.t === 'names' ? '[' + t.v + ']' : t.v).join(' ');\n"
        "        const gtc = _gridParseTrackList(rhsStr, false, true); if (!gtc || gtc === 'none') return null;\n"
        "        return { gtr: ar.gtr, gtc, gta: ar.gta };\n"
        "      }\n"
        "      const lhsStr = lhs.map(t => t.t === 'names' ? '[' + t.v + ']' : t.v).join(' ');\n"
        "      const rhsStr = rhs.map(t => t.t === 'names' ? '[' + t.v + ']' : t.v).join(' ');\n"
        "      const gtr = _gridParseTrackList(lhsStr, true, true), gtc = _gridParseTrackList(rhsStr, true, true);\n"
        "      if (!gtr || !gtc) return null;\n"
        "      return { gtr, gtc, gta: 'none' };\n"
        "    }\n"
        "    if (toks.some(t => t.t === 'str')) {\n"
        "      const ar = _gridParseAreasRows(toks); if (!ar) return null;\n"
        "      return { gtr: ar.gtr, gtc: 'none', gta: ar.gta };\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _gridParseAutoFlowPart = toks => {\n"
        "    let sawFlow = false, sawDense = false, size = 'auto', sawSize = false;\n"
        "    for (const tk of toks) {\n"
        "      if (tk.t !== 'word') return null;\n"
        "      const lw = tk.v.toLowerCase();\n"
        "      if (lw === 'auto-flow') { if (sawFlow || sawSize) return null; sawFlow = true; }\n"
        "      else if (lw === 'dense') { if (sawDense || sawSize) return null; sawDense = true; }\n"
        "      else { if (!sawFlow || sawSize) return null; const ts = _gridCanonTrackSize(tk.v); if (!ts) return null; size = ts.v; sawSize = true; }\n"
        "    }\n"
        "    return sawFlow ? { dense: sawDense, size } : null;\n"
        "  };\n"
        "  const _gridParseShorthand = raw => {\n"
        "    const gt = _gridParseTemplate(raw);\n"
        "    if (gt) return { gtr: gt.gtr, gtc: gt.gtc, gta: gt.gta, gar: 'auto', gac: 'auto', gaf: 'row' };\n"
        "    const toks = _gridToks(raw); if (!toks || !toks.length) return null;\n"
        "    const slIdx = []; for (let i = 0; i < toks.length; i++) if (toks[i].t === 'slash') slIdx.push(i);\n"
        "    if (slIdx.length !== 1) return null;\n"
        "    const lhs = toks.slice(0, slIdx[0]), rhs = toks.slice(slIdx[0] + 1);\n"
        "    if (!lhs.length || !rhs.length) return null;\n"
        "    const afL = _gridParseAutoFlowPart(lhs), afR = _gridParseAutoFlowPart(rhs);\n"
        "    if (afL && afR) return null;\n"
        "    if (afR) {\n"
        "      const lhsStr = lhs.map(t => t.t === 'names' ? '[' + t.v + ']' : t.v).join(' ');\n"
        "      const gtr = _gridParseTrackList(lhsStr, true, true); if (!gtr) return null;\n"
        "      return { gtr, gtc: 'none', gta: 'none', gar: 'auto', gac: afR.size, gaf: afR.dense ? 'column dense' : 'column' };\n"
        "    }\n"
        "    if (afL) {\n"
        "      const rhsStr = rhs.map(t => t.t === 'names' ? '[' + t.v + ']' : t.v).join(' ');\n"
        "      const gtc = _gridParseTrackList(rhsStr, true, true); if (!gtc) return null;\n"
        "      return { gtr: 'none', gtc, gta: 'none', gar: afL.size, gac: 'auto', gaf: afL.dense ? 'row dense' : 'row' };\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _gridFmtTemplate = (gtr, gtc, gta) => {\n"
        "    if (!gta || gta === 'none') {\n"
        "      if (gtr === 'none' && gtc === 'none') return 'none';\n"
        "      return (gtr || 'none') + ' / ' + (gtc || 'none');\n"
        "    }\n"
        "    if (!gtr || gtr === 'none') return '';\n"
        "    const aToks = _gridToks(gta), rToks = _gridToks(gtr);\n"
        "    if (!aToks || !rToks) return '';\n"
        "    const rows = aToks.filter(t => t.t === 'str').map(t => '\"' + t.v + '\"');\n"
        "    if (!rows.length) return '';\n"
        "    const rItems = []; let ri = 0, trail = '';\n"
        "    while (ri < rToks.length) {\n"
        "      let n = ''; if (rToks[ri].t === 'names') { n = rToks[ri].v; ri++; }\n"
        "      if (ri >= rToks.length) { trail = n; break; }\n"
        "      if (rToks[ri].t !== 'word') return '';\n"
        "      if (rToks[ri].v.toLowerCase().startsWith('repeat(')) return '';\n"
        "      rItems.push({ n, sz: rToks[ri].v }); ri++;\n"
        "    }\n"
        "    if (!trail && ri < rToks.length && rToks[ri].t === 'names') { trail = rToks[ri].v; ri++; }\n"
        "    if (ri !== rToks.length || rItems.length !== rows.length) return '';\n"
        "    const out = [];\n"
        "    for (let i = 0; i < rows.length; i++) {\n"
        "      if (rItems[i].n) out.push('[' + rItems[i].n + ']');\n"
        "      out.push(rows[i]);\n"
        "      if (rItems[i].sz !== 'auto') out.push(rItems[i].sz);\n"
        "    }\n"
        "    if (trail) out.push('[' + trail + ']');\n"
        "    let res = out.join(' ');\n"
        "    if (gtc && gtc !== 'none') res += ' / ' + gtc;\n"
        "    return res;\n"
        "  };\n"
        "  const _gridFmtShorthand = m => {\n"
        "    const gtr = m.get('grid-template-rows') || 'none', gtc = m.get('grid-template-columns') || 'none', gta = m.get('grid-template-areas') || 'none';\n"
        "    const gar = m.get('grid-auto-rows') || 'auto', gac = m.get('grid-auto-columns') || 'auto', gaf = m.get('grid-auto-flow') || 'row';\n"
        "    const hasAll = m.has('grid-template-rows') && m.has('grid-template-columns') && m.has('grid-template-areas') && m.has('grid-auto-rows') && m.has('grid-auto-columns') && m.has('grid-auto-flow');\n"
        "    if (!hasAll) return '';\n"
        "    if (gar === 'auto' && gac === 'auto' && gaf === 'row') return _gridFmtTemplate(gtr, gtc, gta);\n"
        "    const isDense = gaf.indexOf('dense') >= 0;\n"
        "    if (gta === 'none' && gtr === 'none' && (gaf === 'row' || gaf === 'row dense' || gaf === 'dense') && gac === 'auto') {\n"
        "      return 'auto-flow' + (isDense ? ' dense' : '') + (gar !== 'auto' ? ' ' + gar : '') + ' / ' + gtc;\n"
        "    }\n"
        "    if (gta === 'none' && gtc === 'none' && (gaf === 'column' || gaf === 'column dense') && gar === 'auto') {\n"
        "      return gtr + ' / auto-flow' + (isDense ? ' dense' : '') + (gac !== 'auto' ? ' ' + gac : '');\n"
        "    }\n"
        "    return '';\n"
        "  };\n"
        "  const getDecl = (s, prop) => {\n"
        "    const pk = canonCssProp(prop);\n"
        "    const [m, pr] = parseDeclsMap(s);\n"
        "    if (pk === 'flex') {\n"
        "      if (m.has('flex')) return m.get('flex');\n"
        "      if (m.has('flex-grow') && m.has('flex-shrink') && m.has('flex-basis') &&\n"
        "          pr.get('flex-grow') === pr.get('flex-shrink') && pr.get('flex-shrink') === pr.get('flex-basis')) {\n"
        "        return m.get('flex-grow') + ' ' + m.get('flex-shrink') + ' ' + m.get('flex-basis');\n"
        "      }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'flex-flow') {\n"
        "      if (m.has('flex-flow')) return m.get('flex-flow');\n"
        "      if (m.has('flex-direction') && m.has('flex-wrap') && pr.get('flex-direction') === pr.get('flex-wrap')) {\n"
        "        const fd = m.get('flex-direction'), fw = m.get('flex-wrap');\n"
        "        if (fw === 'nowrap') return fd;\n"
        "        if (fd === 'row') return fw;\n"
        "        return fd + ' ' + fw;\n"
        "      }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-column') {\n"
        "      if (m.has('grid-column')) { const p = splitSlash(m.get('grid-column')); const a=p[0]||'auto'; const b=p.length>1?(p[1]||'auto'):(isGridIdentOnly(canonGridSide(a))?a:'auto'); return canonGridPair(a, b); }\n"
        "      if (m.has('grid-column-start') || m.has('grid-column-end')) return canonGridPair(m.get('grid-column-start')||'auto', m.get('grid-column-end')||'auto');\n"
        "      if (m.has('grid-area')) { const p = splitSlash(m.get('grid-area')); const rs=p[0]||'auto', cs=p[1]||(isGridIdentOnly(rs)?rs:'auto'), ce=p[3]||(isGridIdentOnly(cs)?cs:'auto'); return canonGridPair(cs, ce); }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-row') {\n"
        "      if (m.has('grid-row')) { const p = splitSlash(m.get('grid-row')); const a=p[0]||'auto'; const b=p.length>1?(p[1]||'auto'):(isGridIdentOnly(canonGridSide(a))?a:'auto'); return canonGridPair(a, b); }\n"
        "      if (m.has('grid-row-start') || m.has('grid-row-end')) return canonGridPair(m.get('grid-row-start')||'auto', m.get('grid-row-end')||'auto');\n"
        "      if (m.has('grid-area')) { const p = splitSlash(m.get('grid-area')); const rs=p[0]||'auto', re=p[2]||(isGridIdentOnly(rs)?rs:'auto'); return canonGridPair(rs, re); }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-column-start' || pk === 'grid-column-end' || pk === 'grid-row-start' || pk === 'grid-row-end') {\n"
        "      if (m.has(pk)) return m.get(pk);\n"
        "      const isCol = pk.startsWith('grid-column'); const isEnd = pk.endsWith('-end');\n"
        "      const sh = isCol ? 'grid-column' : 'grid-row';\n"
        "      if (m.has(sh)) { const p = splitSlash(m.get(sh)); const a = canonGridSide(p[0]); if (!isEnd) return a; if (p.length >= 2) return canonGridSide(p[1]); return isGridIdentOnly(a) ? a : 'auto'; }\n"
        "      if (m.has('grid-area')) { const p = splitSlash(m.get('grid-area')); const rs=canonGridSide(p[0]), cs=p[1]?canonGridSide(p[1]):(isGridIdentOnly(rs)?rs:'auto'), re=p[2]?canonGridSide(p[2]):(isGridIdentOnly(rs)?rs:'auto'), ce=p[3]?canonGridSide(p[3]):(isGridIdentOnly(cs)?cs:'auto'); return isCol ? (isEnd ? ce : cs) : (isEnd ? re : rs); }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-area') {\n"
        "      if (m.has('grid-area')) { const p = splitSlash(m.get('grid-area')); const rs=p[0]||'auto', cs=p[1]||(isGridIdentOnly(rs)?rs:'auto'), re=p[2]||(isGridIdentOnly(rs)?rs:'auto'), ce=p[3]||(isGridIdentOnly(cs)?cs:'auto'); return canonGridArea(rs, cs, re, ce); }\n"
        "      if (m.has('grid-row-start')||m.has('grid-column-start')||m.has('grid-row-end')||m.has('grid-column-end')) return canonGridArea(m.get('grid-row-start')||'auto', m.get('grid-column-start')||'auto', m.get('grid-row-end')||'auto', m.get('grid-column-end')||'auto');\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-template-rows' || pk === 'grid-template-columns' || pk === 'grid-template-areas') {\n"
        "      if (m.has(pk)) return m.get(pk);\n"
        "      if (m.has('grid-template')) { const gt = m.get('grid-template'); if (gt === 'none') return 'none'; const sl = splitSlash(gt); if (sl.length === 2) return pk === 'grid-template-rows' ? sl[0] : (pk === 'grid-template-columns' ? sl[1] : 'none'); }\n"
        "      if (m.has('grid') && m.get('grid') === 'none') return 'none';\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-auto-rows' || pk === 'grid-auto-columns' || pk === 'grid-auto-flow') {\n"
        "      if (m.has(pk)) return m.get(pk);\n"
        "      if (m.has('grid-template') && m.get('grid-template') === 'none') return pk === 'grid-auto-flow' ? 'row' : 'auto';\n"
        "      if (m.has('grid') && m.get('grid') === 'none') return pk === 'grid-auto-flow' ? 'row' : 'auto';\n"
        "      return '';\n"
        "    }\n";
    static constexpr std::string_view kBootPart2Js =
        "    if (pk === 'grid-template') {\n"
        "      if (m.has('grid-template-rows') && m.has('grid-template-columns') && m.has('grid-template-areas')) {\n"
        "        return _gridFmtTemplate(m.get('grid-template-rows'), m.get('grid-template-columns'), m.get('grid-template-areas'));\n"
        "      }\n"
        "      if (m.has('grid-template')) return m.get('grid-template');\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid') {\n"
        "      const fs = _gridFmtShorthand(m); if (fs) return fs;\n"
        "      if (m.has('grid')) { const gp = _gridParseShorthand(m.get('grid')); if (gp) { const nm = new Map([['grid-template-rows', gp.gtr], ['grid-template-columns', gp.gtc], ['grid-template-areas', gp.gta], ['grid-auto-rows', gp.gar !== undefined ? gp.gar : 'auto'], ['grid-auto-columns', gp.gac !== undefined ? gp.gac : 'auto'], ['grid-auto-flow', gp.gaf !== undefined ? gp.gaf : 'row']]); const f = _gridFmtShorthand(nm); if (f) return f; } return m.get('grid'); }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-lanes') {\n"
        "      const fs = _glFmtShorthand(m); if (fs) return fs;\n"
        "      return m.has('grid-lanes') ? m.get('grid-lanes') : '';\n"
        "    }\n"
        "    if (pk === 'grid-template-areas') {\n"
        "      const normQ = s => String(s||'').replace(/'([^'\\\\]*)'/g, '\"$1\"');\n"
        "      return m.has(pk) ? normQ(m.get(pk)) : '';\n"
        "    }\n"
        "    return m.has(pk) ? m.get(pk) : '';\n"
        "  };\n"
        "  const getPrio = (s, prop) => {\n"
        "    const pk = canonCssProp(prop);\n"
        "    const [m, pr] = parseDeclsMap(s);\n"
        "    if (pk === 'flex' && !m.has('flex') && m.has('flex-grow') && m.has('flex-shrink') && m.has('flex-basis')) {\n"
        "      const p = pr.get('flex-grow');\n"
        "      return (p === pr.get('flex-shrink') && p === pr.get('flex-basis')) ? p : '';\n"
        "    }\n"
        "    if (pk === 'flex-flow' && !m.has('flex-flow') && m.has('flex-direction') && m.has('flex-wrap')) {\n"
        "      const p = pr.get('flex-direction');\n"
        "      return (p === pr.get('flex-wrap')) ? p : '';\n"
        "    }\n"
        "    return pr.has(pk) ? pr.get(pk) : '';\n"
        "  };\n"
        "  const SH_CLEAR = {\n"
        "    'grid-column':['grid-column-start','grid-column-end'],\n"
        "    'grid-row':['grid-row-start','grid-row-end'],\n"
        "    'grid-area':['grid-row-start','grid-column-start','grid-row-end','grid-column-end','grid-row','grid-column'],\n"
        "    'grid-template':['grid-template-rows','grid-template-columns','grid-template-areas'],\n"
        "    'grid':['grid-template-rows','grid-template-columns','grid-template-areas','grid-auto-rows','grid-auto-columns','grid-auto-flow','grid-template'],\n"
        "    'grid-lanes':['grid-template-rows','grid-template-columns','grid-template-areas','grid-lanes-direction'],\n"
        "    'gap':['row-gap','column-gap'],\n"
        "    'overflow':['overflow-x','overflow-y'],\n"
        "    'place-content':['align-content','justify-content'],\n"
        "    'place-items':['align-items','justify-items'],\n"
        "    'place-self':['align-self','justify-self']\n"
        "  };\n"
        "  const _gridApplyExpanded = (el, obj, pr) => {\n"
        "    for (const lh of SH_CLEAR['grid']) setS(el, lh, '', '');\n"
        "    setS(el, 'grid', '', '');\n"
        "    if ('gtr' in obj) setS(el, 'grid-template-rows', obj.gtr, pr);\n"
        "    if ('gtc' in obj) setS(el, 'grid-template-columns', obj.gtc, pr);\n"
        "    if ('gta' in obj) setS(el, 'grid-template-areas', obj.gta, pr);\n"
        "    if ('gar' in obj) setS(el, 'grid-auto-rows', obj.gar, pr);\n"
        "    if ('gac' in obj) setS(el, 'grid-auto-columns', obj.gac, pr);\n"
        "    if ('gaf' in obj) setS(el, 'grid-auto-flow', obj.gaf, pr);\n"
        "  };\n"
        "  const _glParsePack = v => { const s = String(v||'').trim().toLowerCase(); return (s === 'normal' || s === 'dense') ? s : ''; };\n"
        "  const _glParseDir = (v, canon) => {\n"
        "    const parts = String(v||'').trim().toLowerCase().split(/\\s+/).filter(Boolean);\n"
        "    if (!parts.length) return '';\n"
        "    if (parts.length === 1 && parts[0] === 'normal') return 'normal';\n"
        "    let axis = '', fillR = false, trackR = false, ord = [];\n"
        "    for (const p of parts) {\n"
        "      if ((p === 'row' || p === 'column') && !axis) { axis = p; }\n"
        "      else if (p === 'fill-reverse' && !fillR) { fillR = true; ord.push(p); }\n"
        "      else if (p === 'track-reverse' && !trackR) { trackR = true; ord.push(p); }\n"
        "      else return '';\n"
        "    }\n"
        "    if (!axis) return '';\n"
        "    if (canon) return axis + (fillR ? ' fill-reverse' : '') + (trackR ? ' track-reverse' : '');\n"
        "    return [axis].concat(ord).join(' ');\n"
        "  };\n"
        "  const _glParseShorthand = v => {\n"
        "    const toks = _gridToks(v); if (!toks || !toks.length) return null;\n"
        "    if (toks.length === 1 && toks[0].t === 'word' && toks[0].v.toLowerCase() === 'none') {\n"
        "      return { gtc:'none', gtr:'none', gta:'none', gld:'column' };\n"
        "    }\n"
        "    let areaStr = '', hasArea = false, axis = '', fillR = false, trackR = false, sawNormal = false, revOrd = [], trToks = [];\n"
        "    for (const tk of toks) {\n"
        "      if (tk.t === 'str' && !hasArea) { hasArea = true; areaStr = tk.v; continue; }\n"
        "      if (tk.t === 'word') {\n"
        "        const lw = tk.v.toLowerCase();\n"
        "        if (lw === 'normal' && !axis && !fillR && !trackR && !sawNormal) { sawNormal = true; continue; }\n"
        "        if ((lw === 'row' || lw === 'column') && !axis && !sawNormal) { axis = lw; continue; }\n"
        "        if (lw === 'fill-reverse' && !fillR && !sawNormal) { fillR = true; revOrd.push(lw); continue; }\n"
        "        if (lw === 'track-reverse' && !trackR && !sawNormal) { trackR = true; revOrd.push(lw); continue; }\n"
        "      }\n"
        "      trToks.push(tk);\n"
        "    }\n"
        "    if ((fillR || trackR) && !axis) return null;\n"
        "    const gld = sawNormal ? 'normal' : [(axis || 'column')].concat(revOrd).join(' ');\n"
        "    const isRow = (axis === 'row');\n"
        "    let trStr = 'none';\n"
        "    if (trToks.length) {\n"
        "      const rawTr = trToks.map(tk => tk.t === 'names' ? '[' + tk.v + ']' : tk.v).join(' ');\n"
        "      const parsedTr = _gridParseTrackList(rawTr, true, true);\n"
        "      if (!parsedTr) return null;\n"
        "      trStr = parsedTr;\n"
        "    }\n"
        "    let gta = 'none';\n"
        "    if (hasArea) {\n"
        "      const cells = areaStr.trim().split(/\\s+/).filter(Boolean);\n"
        "      if (!cells.length) return null;\n"
        "      gta = isRow ? cells.map(c => '\"' + c + '\"').join(' ') : ('\"' + cells.join(' ') + '\"');\n"
        "    }\n"
        "    return isRow ? { gtc:'none', gtr:trStr, gta, gld } : { gtc:trStr, gtr:'none', gta, gld };\n"
        "  };\n"
        "  const _glFmtShorthand = m => {\n"
        "    const gld = m.get('grid-lanes-direction') || '';\n"
        "    if (!gld) return '';\n"
        "    const isRow = gld.startsWith('row');\n"
        "    const tr = isRow ? (m.get('grid-template-rows') || 'none') : (m.get('grid-template-columns') || 'none');\n"
        "    const gta = m.get('grid-template-areas') || 'none';\n"
        "    const out = [];\n"
        "    if (gta && gta !== 'none') {\n"
        "      const aToks = _gridToks(gta);\n"
        "      if (aToks && aToks.length) {\n"
        "        const strs = aToks.filter(t => t.t === 'str').map(t => t.v);\n"
        "        if (strs.length) out.push('\"' + (isRow ? strs.join(' ') : strs[0]) + '\"');\n"
        "      }\n"
        "    }\n"
        "    if (tr && tr !== 'none') out.push(tr);\n"
        "    out.push(gld);\n"
        "    return out.join(' ');\n"
        "  };\n"
        "  const setStyleVal = (el, k, vv, pr) => {\n"
        "    const lk = canonCssProp(k);\n"
        "    const vs = String(vv || '').trim();\n"
        "    if (vs && !/(?:var|attr|if|inherit|ident|random|random-item)\\(/i.test(vs) && !/^(?:initial|inherit|unset|revert|revert-layer|revert-rule)$/i.test(vs)) {\n"
        "      if (lk === 'grid-lanes-pack') { const p = _glParsePack(vs); if (!p) return; vv = p; }\n"
        "      if (lk === 'grid-lanes-direction') { const d = _glParseDir(vs, false); if (!d) return; vv = d; }\n"
        "      if (lk === 'grid-lanes') { const gl = _glParseShorthand(vs); if (!gl) return; for (const lh of SH_CLEAR['grid-lanes']) setS(el, lh, '', ''); setS(el, 'grid-lanes', '', ''); setS(el, 'grid-template-rows', gl.gtr, pr); setS(el, 'grid-template-columns', gl.gtc, pr); setS(el, 'grid-template-areas', gl.gta, pr); setS(el, 'grid-lanes-direction', gl.gld, pr); return; }\n"
        "      if (lk === 'grid') { const g = _gridParseShorthand(vs); if (!g) return; _gridApplyExpanded(el, g, pr); return; }\n"
        "      if (lk === 'grid-template') { const gt = _gridParseTemplate(vs); if (!gt) return; setS(el, 'grid-template', '', ''); setS(el, 'grid', '', ''); setS(el, 'grid-template-rows', gt.gtr, pr); setS(el, 'grid-template-columns', gt.gtc, pr); setS(el, 'grid-template-areas', gt.gta, pr); return; }\n"
        "      if (lk === 'grid-template-columns' || lk === 'grid-template-rows') { const tl = _gridParseTrackList(vs, true, true); if (!tl) return; vv = tl; }\n"
        "    }\n"
        "    if (globalThis._gravityOnStyleSet) globalThis._gravityOnStyleSet(el, lk, vv);\n"
        "    if (SH_CLEAR[lk]) { for (const lh of SH_CLEAR[lk]) setS(el, lh, '', ''); }\n"
        "    if (lk === 'grid-column-start' || lk === 'grid-column-end') setS(el, 'grid-column', '', '');\n"
        "    if (lk === 'grid-row-start' || lk === 'grid-row-end') setS(el, 'grid-row', '', '');\n"
        "    setS(el, lk, vv, pr);\n"
        "  };\n"
        "  const _gridSerializeCssText = raw => {\n"
        "    const [m, pr] = parseDeclsMap(raw || '');\n"
        "    const hasAllT = m.has('grid-template-rows') && m.has('grid-template-columns') && m.has('grid-template-areas');\n"
        "    const hasAllG = hasAllT && m.has('grid-auto-rows') && m.has('grid-auto-columns') && m.has('grid-auto-flow');\n"
        "    const gSh = hasAllG ? _gridFmtShorthand(m) : '';\n"
        "    const gtSh = (!gSh && hasAllT) ? _gridFmtTemplate(m.get('grid-template-rows'), m.get('grid-template-columns'), m.get('grid-template-areas')) : '';\n"
        "    const out = []; let emittedG = false, emittedGT = false;\n"
        "    for (const [k, v] of m.entries()) {\n"
        "      const p = pr.get(k) || '';\n"
        "      if (gSh && (k==='grid-template-rows'||k==='grid-template-columns'||k==='grid-template-areas'||k==='grid-auto-rows'||k==='grid-auto-columns'||k==='grid-auto-flow')) {\n"
        "        if (!emittedG) { emittedG = true; out.push('grid: ' + gSh + (p ? ' !' + p : '') + ';'); }\n"
        "        continue;\n"
        "      }\n"
        "      if (gtSh && (k==='grid-template-rows'||k==='grid-template-columns'||k==='grid-template-areas')) {\n"
        "        if (!emittedGT) { emittedGT = true; out.push('grid-template: ' + gtSh + (p ? ' !' + p : '') + ';'); }\n"
        "        continue;\n"
        "      }\n"
        "      out.push(k + ': ' + v + (p ? ' !' + p : '') + ';');\n"
        "    }\n"
        "    return out.join(' ');\n"
        "  };\n"
        "  Object.defineProperty(ep, 'style', {\n"
        "    get(){ const el = this; return new Proxy({}, {\n"
        "      set(_, p, v){ if(p==='cssText'){ el.setAttributeNS(null, 'style', ''); const rs = v==null?'':String(v); const [dm, dp] = parseDeclsMap(rs); for (const [dk, dv] of dm.entries()) setStyleVal(el, dk, dv, dp.get(dk)||''); } else { const [vv, pr] = stripImp(v==null?'':String(v)); setStyleVal(el, toKebab(p), vv, pr); } return true; },\n"
        "      get(_, p){\n"
        "        if (p === 'cssText') return _gridSerializeCssText(el.getAttributeNS(null, 'style') || '');\n"
        "        if (p === 'length') return parseDeclsMap(el.getAttributeNS(null, 'style') || '')[0].size;\n"
        "        if (p === 'item') return idx => { const ks = Array.from(parseDeclsMap(el.getAttributeNS(null, 'style') || '')[0].keys()); const i = idx | 0; return (i >= 0 && i < ks.length) ? ks[i] : ''; };\n"
        "        if (p === 'setProperty') return (k,v,pr='')=>setStyleVal(el, toKebab(k), v==null?'':String(v), pr==null?'':String(pr));\n"
        "        if (p === 'getPropertyValue') return k => getDecl(el.getAttributeNS(null, 'style')||'', k);\n"
        "        if (p === 'getPropertyPriority') return k => getPrio(el.getAttributeNS(null, 'style')||'', k);\n"
        "        if (p === 'removeProperty') return k => { const prev = getDecl(el.getAttributeNS(null, 'style')||'', k); setStyleVal(el, toKebab(k), '', ''); return prev; };\n"
        "        return getDecl(el.getAttributeNS(null, 'style')||'', String(p));\n"
        "      },\n"
        "      has(_, p){\n"
        "        if (typeof p === 'symbol') return false;\n"
        "        if (p==='cssText'||p==='length'||p==='item'||p==='setProperty'||p==='getPropertyValue'||p==='getPropertyPriority'||p==='removeProperty'||p==='parentRule') return true;\n"
        "        return !!(globalThis._gravityHasCssProp && globalThis._gravityHasCssProp(toKebab(String(p))));\n"
        "      }\n"
        "    }); },\n"
        "    set(v){ this.setAttributeNS(null, 'style', v==null?'':String(v)); },\n"
        "    configurable: true\n"
        "  });\n"
        "  const toAttrKebab = p => String(p).replace(/[A-Z]/g, m => '-' + m.toLowerCase());\n"
        "  const toDatasetKey = s => s.replace(/-([a-z])/g, (_, c) => c.toUpperCase());\n"
        "  const datasetMapEntries = el => {\n"
        "    const out = [];\n"
        "    const attrs = el.attributes;\n"
        "    for (let i = 0; i < (attrs ? attrs.length : 0); i++) {\n"
        "      const a = attrs[i];\n"
        "      const nm = a ? a.localName : '';\n"
        "      if (nm && nm.startsWith('data-') && !/[A-Z]/.test(nm.slice(5))) out.push([toDatasetKey(nm.slice(5)), a.value]);\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  Object.defineProperty(ep, 'dataset', { get(){ const el = this; return new Proxy({}, {\n"
        "    set(_, p, v){ if(/-[a-z]/.test(String(p))) throw new DOMException('Invalid dataset key','SyntaxError'); el.setAttribute('data-' + toAttrKebab(p), String(v)); return true; },\n"
        "    get(_, p){ if(typeof p==='symbol') return undefined; if(/-[a-z]/.test(String(p))) return undefined; return el.getAttribute('data-' + toAttrKebab(p)); },\n"
        "    has(_, p){ if(typeof p==='symbol'||/-[a-z]/.test(String(p))) return false; return el.hasAttribute('data-' + toAttrKebab(p)); },\n"
        "    deleteProperty(_, p){ if(typeof p==='symbol'||/-[a-z]/.test(String(p))) return true; el.removeAttribute('data-' + toAttrKebab(p)); return true; },\n"
        "    ownKeys(){ return datasetMapEntries(el).map(e => e[0]); },\n"
        "    getOwnPropertyDescriptor(_, p){ if(typeof p==='string'&&!/-[a-z]/.test(p)&&el.hasAttribute('data-' + toAttrKebab(p))) return { enumerable:true, configurable:true, writable:true, value:el.getAttribute('data-' + toAttrKebab(p)) }; return undefined; }\n"
        "  }); }, configurable: true });\n"
        "  class DOMTokenList {\n"
        "    constructor(el, attr='class', supported=null){ this._el=el; this._attr=attr; this._supported=supported; }\n"
        "    _raw(){ const a=this._el.getAttribute(this._attr); return a===null ? '' : String(a); }\n"
        "    _write(v){ const _hadTr = globalThis._gravityPreClassSnap ? globalThis._gravityPreClassSnap(this._el) : false; this._el.setAttribute(this._attr, String(v)); if (_hadTr && globalThis._gravityPostClassSnap) globalThis._gravityPostClassSnap(this._el); }\n"
        "    _list(){ const seen=[]; const raw=this._raw().split(/[\\t\\n\\f\\r ]+/).filter(Boolean); for(const x of raw) if(!seen.includes(x)) seen.push(x); return seen; }\n"
        "    get length(){ return this._list().length; }\n"
        "    get value(){ return this._raw(); }\n"
        "    set value(v){ this._write(v); }\n"
        "    item(i){ const a = this._list(); return (i>=0&&i<a.length)?a[i]:null; }\n"
        "    contains(c){ return this._list().includes(String(c)); }\n"
        "    add(...cs){ const a = this._list(); cs.forEach(c => { c=String(c); if(c==='') throw new DOMException('Empty token','SyntaxError'); if(/[\\t\\n\\f\\r ]/.test(c)) throw new DOMException('Invalid space','InvalidCharacterError'); if(!a.includes(c)) a.push(c); }); this._write(a.join(' ')); }\n"
        "    remove(...cs){ const rs = cs.map(String); rs.forEach(c=>{ if(c==='') throw new DOMException('Empty token','SyntaxError'); if(/[\\t\\n\\f\\r ]/.test(c)) throw new DOMException('Invalid space','InvalidCharacterError'); }); const rem = this._list().filter(x => !rs.includes(x)); if (!this._el.hasAttribute(this._attr) && rem.length === 0) return; this._write(rem.join(' ')); }\n"
        "    replace(o, n){ o=String(o); n=String(n); if(!o||!n) throw new DOMException('Empty','SyntaxError'); if(/[\\t\\n\\f\\r ]/.test(o)||/[\\t\\n\\f\\r ]/.test(n)) throw new DOMException('Space','InvalidCharacterError'); const a=this._list(); const io=a.indexOf(o); if(io<0) return false; const inew=a.indexOf(n); if(inew>=0){ const keep=Math.min(io,inew); a[keep]=n; const out=[]; for(let i=0;i<a.length;i++){ if(i===keep||(a[i]!==o&&a[i]!==n)) out.push(a[i]); } this._write(out.join(' ')); } else { a[io]=n; this._write(a.join(' ')); } return true; }\n"
        "    toggle(c, f){ c=String(c); if(!c) throw new DOMException('Empty','SyntaxError'); if(/[\\t\\n\\f\\r ]/.test(c)) throw new DOMException('Space','InvalidCharacterError'); const a = this._list(); const has = a.includes(c); const want = (f !== undefined) ? !!f : !has; if (want === has) return want; if (want) a.push(c); else a.splice(a.indexOf(c), 1); if (!this._el.hasAttribute(this._attr) && a.length === 0) return want; this._write(a.join(' ')); return want; }\n"
        "    supports(t){ if(!this._supported) throw new TypeError('Unsupported'); return this._supported.includes(String(t).toLowerCase()); }\n"
        "    toString(){ return this._raw(); }\n"
        "  }\n"
        "  DOMTokenList.prototype.keys = Array.prototype.keys;\n"
        "  DOMTokenList.prototype.values = Array.prototype.values;\n"
        "  DOMTokenList.prototype.entries = Array.prototype.entries;\n"
        "  DOMTokenList.prototype.forEach = Array.prototype.forEach;\n"
        "  DOMTokenList.prototype[Symbol.iterator] = Array.prototype[Symbol.iterator];\n"
        "  Object.defineProperty(DOMTokenList.prototype, Symbol.toStringTag, { value: 'DOMTokenList', configurable: true });\n"
        "  globalThis.DOMTokenList = DOMTokenList;\n"
        "  const makeTokenListProxy = (el, attr, sup=null) => new Proxy(new DOMTokenList(el, attr, sup), {\n"
        "    get(t, p, r){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)){ const a=t._list(); const i=Number(p); return i<a.length?a[i]:undefined; } return Reflect.get(t, p, r); },\n"
        "    has(t, p){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)) return Number(p)<t._list().length; return p in t; },\n"
        "    ownKeys(t){ const a=t._list(); const ks=[]; for(let i=0;i<a.length;i++) ks.push(String(i)); return ks.concat(Reflect.ownKeys(t)); },\n"
        "    getOwnPropertyDescriptor(t, p){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)){ const a=t._list(); const i=Number(p); if(i<a.length) return {enumerable:true,configurable:true,value:a[i]}; } return Reflect.getOwnPropertyDescriptor(t,p); }\n"
        "  });\n"
        "  globalThis._gravityMakeDtl = makeTokenListProxy;\n"
        "  const clCache = new WeakMap();\n"
        "  Object.defineProperty(ep, 'classList', {\n"
        "    get(){ let c = clCache.get(this); if(!c){ c = makeTokenListProxy(this, 'class', null); clCache.set(this, c); } return c; },\n"
        "    set(v){ this.classList.value = String(v); },\n"
        "    configurable: true\n"
        "  });\n"
        "  const _objRealm = new WeakMap(); const _revokedProxies = new WeakSet();\n"
        "  const _origProxyRevocable = globalThis.Proxy.revocable;\n"
        "  globalThis.Proxy.revocable = (t, h) => { const res = _origProxyRevocable(t, h); const origRev = res.revoke; res.revoke = () => { _revokedProxies.add(res.proxy); origRev(); }; return res; };\n"
        "  globalThis._gravityObjRealm = _objRealm; globalThis._gravityRevokedProxies = _revokedProxies;\n"
        "  globalThis._gravityGetRealm = o => (o && (typeof o === 'object' || typeof o === 'function')) ? (_objRealm.get(o) || globalThis) : globalThis;\n"
        "  const _incWinStack = [];\n"
        "  globalThis._gravityIncumbentWin = () => _incWinStack.length ? _incWinStack[_incWinStack.length - 1] : null;\n"
        "  globalThis._gravityWithInc = (w, fn) => { _incWinStack.push(w); try { return fn(); } finally { _incWinStack.pop(); } };\n"
        "  globalThis._gravityIsRevokedProxy = o => _revokedProxies.has(o);\n"
        "  globalThis._gravityCurEv = undefined;\n"
        "  Object.defineProperty(globalThis, 'event', { get(){ return globalThis._gravityCurEv; }, set(v){ Object.defineProperty(this, 'event', { value: v, writable: true, configurable: true, enumerable: true }); }, configurable: true });\n"
        "  const _nextEvTs = () => (globalThis.performance && globalThis.performance.now) ? Number(globalThis.performance.now()) : 0;\n"
        "  class Event {\n"
        "    constructor(t, o){ if(arguments.length<1) throw new TypeError('Event requires type'); this.type=String(t); this.bubbles=!!(o&&o.bubbles); this.cancelable=!!(o&&o.cancelable); this.composed=!!(o&&o.composed); this.defaultPrevented=false; this._cancelBubble=false; this._stopped=false; this._stopped_imm=false; this._prevented=false; this._inPassive=false; this._initialized=true; this.eventPhase=0; this.target=null; this.srcElement=null; this.currentTarget=null; this.isTrusted=false; this.timeStamp=_nextEvTs(); this._cp=[]; }\n"
        "    get cancelBubble(){ return !!this._stopped; }\n"
        "    set cancelBubble(v){ if(v){ this._stopped=true; this._cancelBubble=true; } }\n"
        "    get returnValue(){ return !this.defaultPrevented; }\n"
        "    set returnValue(v){ if(!v) this.preventDefault(); }\n"
        "    composedPath(){ return this.eventPhase ? (this._composedPathArr || this._cp || []) : []; }\n"
        "    stopPropagation(){ this._stopped=true; this._cancelBubble=true; }\n"
        "    stopImmediatePropagation(){ this._stopped=true; this._stopped_imm=true; this._cancelBubble=true; }\n"
        "    preventDefault(){ if(this.cancelable && !this._inPassive){ this._prevented=true; this.defaultPrevented=true; } }\n"
        "    initEvent(t, b=false, c=false){ if(this._dispatching) return; if(arguments.length<1) throw new TypeError('initEvent requires type'); this.type=String(t); this.bubbles=!!b; this.cancelable=!!c; this._initialized=true; this._stopped=false; this._stopped_imm=false; this._cancelBubble=false; this._prevented=false; this.defaultPrevented=false; }\n"
        "  }\n"
        "  Event.NONE=0; Event.CAPTURING_PHASE=1; Event.AT_TARGET=2; Event.BUBBLING_PHASE=3;\n"
        "  Object.assign(Event.prototype, { NONE:0, CAPTURING_PHASE:1, AT_TARGET:2, BUBBLING_PHASE:3 });\n"
        "  Object.defineProperty(Event.prototype, Symbol.toStringTag, { value: 'Event', configurable: true });\n"
        "  class CustomEvent extends Event { constructor(t, o){ if(arguments.length<1) throw new TypeError('CustomEvent requires type'); super(t, o); this.detail=(o&&o.detail!==undefined)?o.detail:null; } initCustomEvent(t,b=false,c=false,d=null){ if(this._dispatching) return; if(arguments.length<1) throw new TypeError('initCustomEvent requires type'); this.initEvent(t,b,c); this.detail=d; } }\n"
        "  class UIEvent extends Event { constructor(t, o){ super(t, o); const v=(o&&o.view!==undefined)?o.view:null; if(v!==null&&v!==globalThis&&!(typeof v==='object'&&v.window===v)) throw new TypeError('UIEvent view must be Window'); this.view=v; this.detail=(o&&o.detail)||0; this.which=(o&&o.which)||0; } initUIEvent(t,b=false,c=false,v=null,d=0){ if(this._dispatching) return; this.initEvent(t,b,c); this.view=v||null; this.detail=d|0; } }\n"
        "  class MouseEvent extends UIEvent {\n"
        "    constructor(t, o){ super(t, o); this.screenX=(o&&o.screenX)||0; this.screenY=(o&&o.screenY)||0; this.clientX=(o&&o.clientX)||0; this.clientY=(o&&o.clientY)||0; this.button=(o&&o.button)||0; this.buttons=(o&&o.buttons)||0; this.relatedTarget=(o&&o.relatedTarget)||null; this.ctrlKey=!!(o&&o.ctrlKey); this.shiftKey=!!(o&&o.shiftKey); this.altKey=!!(o&&o.altKey); this.metaKey=!!(o&&o.metaKey); }\n"
        "    get x(){ return this.clientX; } get y(){ return this.clientY; }\n"
        "    get pageX(){ return this.clientX + ((globalThis.document&&globalThis.document.documentElement)?globalThis.document.documentElement.scrollLeft:0); }\n"
        "    get pageY(){ return this.clientY + ((globalThis.document&&globalThis.document.documentElement)?globalThis.document.documentElement.scrollTop:0); }\n"
        "    get offsetX(){ if(this.target&&this.target.getBoundingClientRect){ const r=this.target.getBoundingClientRect(); return this.clientX - r.left; } return this.clientX; }\n"
        "    get offsetY(){ if(this.target&&this.target.getBoundingClientRect){ const r=this.target.getBoundingClientRect(); return this.clientY - r.top; } return this.clientY; }\n"
        "    getModifierState(k){ if(k==='Control') return this.ctrlKey; if(k==='Shift') return this.shiftKey; if(k==='Alt') return this.altKey; if(k==='Meta') return this.metaKey; return false; }\n"
        "    initMouseEvent(t,b=false,c=false,v=null,d=0,sx=0,sy=0,cx=0,cy=0,ck=false,ak=false,sk=false,mk=false,btn=0,rt=null){ if(this._dispatching) return; this.initUIEvent(t,b,c,v,d); this.screenX=sx||0; this.screenY=sy||0; this.clientX=cx||0; this.clientY=cy||0; this.button=btn||0; this.relatedTarget=rt||null; this.ctrlKey=!!ck; this.altKey=!!ak; this.shiftKey=!!sk; this.metaKey=!!mk; }\n"
        "  }\n"
        "  class FocusEvent extends UIEvent { constructor(t, o){ super(t, o); this.relatedTarget=(o&&o.relatedTarget)||null; } }\n"
        "  class KeyboardEvent extends UIEvent {\n"
        "    constructor(t, o){ super(t, o); this.key=(o&&o.key)||''; this.code=(o&&o.code)||''; this.location=(o&&o.location)||0; this.ctrlKey=!!(o&&o.ctrlKey); this.shiftKey=!!(o&&o.shiftKey); this.altKey=!!(o&&o.altKey); this.metaKey=!!(o&&o.metaKey); this.repeat=!!(o&&o.repeat); this.isComposing=!!(o&&o.isComposing); this.charCode=(o&&o.charCode)||0; this.keyCode=(o&&o.keyCode)||0; this.which=(o&&o.which)||0; }\n"
        "    getModifierState(k){ if(k==='Control') return this.ctrlKey; if(k==='Shift') return this.shiftKey; if(k==='Alt') return this.altKey; if(k==='Meta') return this.metaKey; return false; }\n"
        "    initKeyboardEvent(t,b=false,c=false,v=null,k='',loc=0,ck=false,ak=false,sk=false,mk=false){ if(this._dispatching) return; this.initUIEvent(t,b,c,v,0); this.key=String(k||''); this.location=loc|0; this.ctrlKey=!!ck; this.altKey=!!ak; this.shiftKey=!!sk; this.metaKey=!!mk; }\n"
        "  }\n"
        "  class InputEvent extends UIEvent { constructor(t, o){ super(t, o); this.data=(o&&o.data!==undefined)?o.data:null; this.isComposing=!!(o&&o.isComposing); this.inputType=(o&&o.inputType)||''; } }\n"
        "  class WheelEvent extends MouseEvent { constructor(t, o){ super(t, o); this.deltaX=(o&&o.deltaX)||0; this.deltaY=(o&&o.deltaY)||0; this.deltaZ=(o&&o.deltaZ)||0; this.deltaMode=(o&&o.deltaMode)||0; } }\n"
        "  class PointerEvent extends MouseEvent { constructor(t, o){ super(t, o); this.pointerId=(o&&o.pointerId)||0; this.pointerType=(o&&o.pointerType)||''; this.isPrimary=!!(o&&o.isPrimary); } }\n"
        "  class DragEvent extends MouseEvent { constructor(t, o){ super(t, o); this.dataTransfer=(o&&o.dataTransfer)||null; } }\n"
        "  class CompositionEvent extends UIEvent { constructor(t, o){ super(t, o); this.data=(o&&o.data!==undefined)?o.data:''; } initCompositionEvent(t,b=false,c=false,v=null,d=''){ if(this._dispatching) return; this.initUIEvent(t,b,c,v,0); this.data=d==null?'':String(d); } }\n"
        "  class TextEvent extends UIEvent { constructor(t, o){ super(t, o); this.data=(o&&o.data!==undefined)?o.data:''; } initTextEvent(t,b=false,c=false,v=null,d=''){ if(this._dispatching) return; this.initUIEvent(t,b,c,v,0); this.data=d==null?'':String(d); } }\n"
        "  class TouchEvent extends UIEvent { constructor(t, o){ super(t, o); this.touches=(o&&o.touches)||[]; this.targetTouches=(o&&o.targetTouches)||[]; this.changedTouches=(o&&o.changedTouches)||[]; this.altKey=!!(o&&o.altKey); this.metaKey=!!(o&&o.metaKey); this.ctrlKey=!!(o&&o.ctrlKey); this.shiftKey=!!(o&&o.shiftKey); } }\n"
        "  class BeforeUnloadEvent extends Event { constructor(t='', o){ super(t, o); this._retVal=''; } get returnValue(){ return this._retVal; } set returnValue(v){ this._retVal=String(v); } }\n"
        "  class DeviceMotionEvent extends Event { constructor(t, o){ super(t, o); this.acceleration=(o&&o.acceleration)||null; this.accelerationIncludingGravity=(o&&o.accelerationIncludingGravity)||null; this.rotationRate=(o&&o.rotationRate)||null; this.interval=(o&&o.interval)||0; } }\n"
        "  class DeviceOrientationEvent extends Event { constructor(t, o){ super(t, o); this.alpha=(o&&o.alpha!==undefined)?o.alpha:null; this.beta=(o&&o.beta!==undefined)?o.beta:null; this.gamma=(o&&o.gamma!==undefined)?o.gamma:null; this.absolute=!!(o&&o.absolute); } }\n"
        "  class GamepadEvent extends Event { constructor(t, o){ super(t, o); this.gamepad=(o&&o.gamepad)||null; } }\n"
        "  class MessageEvent extends Event { constructor(t, o){ super(t, o); this.data=(o&&o.data!==undefined)?o.data:null; this.origin=(o&&o.origin)||''; this.lastEventId=(o&&o.lastEventId)||''; this.source=(o&&o.source)||null; this.ports=(o&&o.ports)||[]; } initMessageEvent(t,b=false,c=false,d=null,orig='',lei='',src=null,ports=[]){ if(this._dispatching) return; this.initEvent(t,b,c); this.data=d; this.origin=String(orig||''); this.lastEventId=String(lei||''); this.source=src||null; this.ports=ports||[]; } }\n"
        "  class AnimationEvent extends Event { constructor(t, o){ super(t, o); this.animationName=(o&&o.animationName)||''; this.elapsedTime=(o&&o.elapsedTime)||0; this.pseudoElement=(o&&o.pseudoElement)||''; } }\n"
        "  class TransitionEvent extends Event { constructor(t, o){ super(t, o); this.propertyName=(o&&o.propertyName)||''; this.elapsedTime=(o&&o.elapsedTime)||0; this.pseudoElement=(o&&o.pseudoElement)||''; } }\n"
        "  class ProgressEvent extends Event { constructor(t, o){ super(t, o); this.lengthComputable=!!(o&&o.lengthComputable); this.loaded=(o&&o.loaded)||0; this.total=(o&&o.total)||0; } }\n"
        "  class ErrorEvent extends Event { constructor(t, o){ super(t, o); this.message=(o&&o.message)||''; this.filename=(o&&o.filename)||''; this.lineno=(o&&o.lineno)||0; this.colno=(o&&o.colno)||0; this.error=(o&&o.error)||null; } }\n"
        "  class PromiseRejectionEvent extends Event { constructor(t, o){ super(t, o); this.promise=o&&o.promise; this.reason=o&&o.reason; } }\n"
        "  class StorageEvent extends Event { constructor(t, o){ super(t, o); this.key=(o&&o.key)||null; this.oldValue=(o&&o.oldValue)||null; this.newValue=(o&&o.newValue)||null; this.url=(o&&o.url)||''; this.storageArea=(o&&o.storageArea)||null; } initStorageEvent(t,b=false,c=false,k=null,ov=null,nv=null,u='',sa=null){ if(this._dispatching) return; this.initEvent(t,b,c); this.key=k; this.oldValue=ov; this.newValue=nv; this.url=u||''; this.storageArea=sa||null; } }\n"
        "  class HashChangeEvent extends Event { constructor(t, o){ super(t, o); this.oldURL=(o&&o.oldURL)||''; this.newURL=(o&&o.newURL)||''; } }\n"
        "  const _isPassiveDefType = t => t==='wheel'||t==='mousewheel'||t==='touchstart'||t==='touchmove';\n"
        "  const _isPassiveDefNode = n => n===globalThis || n===globalThis.document || (globalThis.document && (n===globalThis.document.documentElement || n===globalThis.document.body));\n"
        "  const _winEvLs = Object.create(null); const _winChLs = { message:[], popstate:[] };\n"
        "  globalThis._gravityWinEvLs = _winEvLs; globalThis._gravityWinChLs = _winChLs;\n"
        "  class EventTarget {\n"
        "    constructor(){ this._etLs = Object.create(null); }\n"
        "    addEventListener(t, fn, o){\n"
        "      if(!fn) return;\n"
        "      const self=(this===undefined||this===null)?globalThis:this;\n"
        "      if(self!==globalThis && !self._gravityIsWinRealm && globalThis.Node && self instanceof globalThis.Node && self.addEventListener!==EventTarget.prototype.addEventListener){ return self.addEventListener(t, fn, o); }\n"
        "      const k=String(t);\n"
        "      const cap=!!(typeof o==='object'&&o?o.capture:o);\n"
        "      const once=!!(typeof o==='object'&&o&&o.once);\n"
        "      const sig=(typeof o==='object'&&o&&o.signal)?o.signal:null;\n"
        "      if(sig && sig.aborted) return;\n"
        "      if(sig && typeof sig.addEventListener==='function'){ const rm=()=>self.removeEventListener(t, fn, o); sig.addEventListener('abort', rm, {once:true}); }\n"
        "      const hasP=(typeof o==='object'&&o&&o.passive!==undefined);\n"
        "      const pass=hasP?!!o.passive:(_isPassiveDefType(k)&&(_isPassiveDefNode(self)||!!self._gravityIsWinRealm));\n"
        "      if (self === globalThis) {\n"
        "        if((k==='message'||k==='popstate')&&typeof fn==='function'){ if(!_winChLs[k].includes(fn)) _winChLs[k].push(fn); return; }\n"
        "        if(!_winEvLs[k]) _winEvLs[k]=[];\n"
        "        if(!_winEvLs[k].some(x=>x.fn===fn&&x.cap===cap)) _winEvLs[k].push({fn,cap,once,pass});\n"
        "        return;\n"
        "      }\n"
        "      if(!self._etLs) self._etLs=Object.create(null);\n"
        "      if(!self._etLs[k]) self._etLs[k]=[];\n"
        "      if(self._etLs[k].some(x=>x.fn===fn&&x.cap===cap)) return;\n"
        "      self._etLs[k].push({fn,cap,once,pass});\n"
        "    }\n"
        "    removeEventListener(t, fn, o){\n"
        "      const self=(this===undefined||this===null)?globalThis:this;\n"
        "      if(self!==globalThis && !self._gravityIsWinRealm && globalThis.Node && self instanceof globalThis.Node && self.removeEventListener!==EventTarget.prototype.removeEventListener){ return self.removeEventListener(t, fn, o); }\n"
        "      const k=String(t); const cap=!!(typeof o==='object'&&o?o.capture:o);\n"
        "      if (self === globalThis) {\n"
        "        if((k==='message'||k==='popstate') && _winChLs[k]) _winChLs[k]=_winChLs[k].filter(x=>x!==fn);\n"
        "        if(_winEvLs[k]) _winEvLs[k]=_winEvLs[k].filter(x=>x.fn!==fn||x.cap!==cap);\n"
        "        if((k==='load'||k==='pageshow')&&globalThis._gravityOrigWinRem) globalThis._gravityOrigWinRem(k, fn, o);\n"
        "        return;\n"
        "      }\n"
        "      if(!self._etLs||!self._etLs[k]) return;\n"
        "      self._etLs[k]=self._etLs[k].filter(x=>x.fn!==fn||x.cap!==cap);\n"
        "    }\n"
        "    dispatchEvent(ev){\n"
        "      const self=(this===undefined||this===null)?globalThis:this;\n"
        "      if(self!==globalThis && !self._gravityIsWinRealm && globalThis.Node && self instanceof globalThis.Node && self.dispatchEvent!==EventTarget.prototype.dispatchEvent){ return self.dispatchEvent(ev); }\n"
        "      if(!ev||!(ev instanceof Event)) throw new TypeError('dispatchEvent requires Event');\n"
        "      if(ev._dispatching||!ev._initialized) throw new DOMException('Invalid state','InvalidStateError');\n"
        "      ev._dispatching=true; ev.target=self; ev.srcElement=self; ev.currentTarget=self; ev.eventPhase=2; ev._cp=[self];\n"
        "      const ls = (self === globalThis) ? (_winEvLs[ev.type]||[]).slice() : ((self._etLs&&self._etLs[ev.type])?self._etLs[ev.type].slice():[]);\n"
        "      try{\n"
        "        for(const l of ls){\n"
        "          if(ev._stopped_imm) break;\n"
        "          if(l.once) self.removeEventListener(ev.type, l.fn, l.cap);\n"
        "          const prevP=ev._inPassive; if(l.pass) ev._inPassive=true;\n"
        "          const lr = _objRealm.get(l.fn) || globalThis;\n"
        "          const prevEv = lr._gravityCurEv;\n"
        "          lr._gravityCurEv = ev;\n"
        "          try{\n"
        "            if(_revokedProxies.has(l.fn)) throw new TypeError('Cannot perform get on revoked Proxy');\n"
        "            if(typeof l.fn==='function') l.fn.call(self, ev);\n"
        "            else if(l.fn&&typeof l.fn==='object'){ const he=l.fn.handleEvent; if(_revokedProxies.has(he)) throw new TypeError('Cannot perform get on revoked Proxy'); if(typeof he==='function') he.call(l.fn, ev); else throw new TypeError('EventListener.handleEvent is not callable'); }\n"
        "          }catch(e){ globalThis._gravityReportError(e, e&&e.message, l.fn); } finally { lr._gravityCurEv = prevEv; ev._inPassive=prevP; }\n"
        "        }\n"
        "        const errFn = (self===globalThis) ? globalThis._gravityWinErrFn : self._gravityWinErrFn;\n"
        "        if((self===globalThis || self._gravityIsWinRealm) && ev.type==='error' && ev instanceof ErrorEvent && !ev._fromReportError && errFn){\n"
        "          const lr = _objRealm.get(errFn) || self;\n"
        "          const prevEv = lr._gravityCurEv; lr._gravityCurEv = ev;\n"
        "          try{ errFn.call(self, ev.message, ev.filename, ev.lineno, ev.colno, ev.error); }catch(e){ globalThis._gravityReportError(e, e&&e.message, errFn); } finally { lr._gravityCurEv = prevEv; }\n"
        "        }\n"
        "      } finally { ev.currentTarget=null; ev.eventPhase=0; ev._dispatching=false; }\n"
        "      return !ev.defaultPrevented;\n"
        "    }\n"
        "  }\n"
        "  class FileReader extends EventTarget {\n"
        "    constructor(){ super(); this.readyState=0; this.result=null; this.error=null; }\n"
        "    readAsText(){}\n"
        "    readAsArrayBuffer(){}\n"
        "    abort(){}\n"
        "  }\n"
        "  if (globalThis.performance) Object.setPrototypeOf(globalThis.performance, EventTarget.prototype);\n"
        "  globalThis.top = globalThis;\n"
        "  globalThis.Event = Event; globalThis.CustomEvent = CustomEvent; globalThis.UIEvent = UIEvent; globalThis.MouseEvent = MouseEvent; globalThis.FocusEvent = FocusEvent; globalThis.KeyboardEvent = KeyboardEvent; globalThis.InputEvent = InputEvent; globalThis.WheelEvent = WheelEvent; globalThis.PointerEvent = PointerEvent; globalThis.DragEvent = DragEvent; globalThis.CompositionEvent = CompositionEvent; globalThis.TextEvent = TextEvent; globalThis.TouchEvent = TouchEvent; globalThis.BeforeUnloadEvent = BeforeUnloadEvent; globalThis.DeviceMotionEvent = DeviceMotionEvent; globalThis.DeviceOrientationEvent = DeviceOrientationEvent; globalThis.GamepadEvent = GamepadEvent; globalThis.MessageEvent = MessageEvent; globalThis.AnimationEvent = AnimationEvent; globalThis.TransitionEvent = TransitionEvent; globalThis.ProgressEvent = ProgressEvent; globalThis.ErrorEvent = ErrorEvent; globalThis.PromiseRejectionEvent = PromiseRejectionEvent; globalThis.StorageEvent = StorageEvent; globalThis.HashChangeEvent = HashChangeEvent; globalThis.EventTarget = EventTarget; globalThis.FileReader = FileReader;\n"
        "  globalThis._gravityPendingUpgrade = null;\n"
        "  globalThis._gravityRunCustomCtor = function(C){ return Reflect.construct(C, [], C); };\n"
        "  globalThis.HTMLElement = function HTMLElement(){ if (globalThis._gravityPendingUpgrade) { const u = globalThis._gravityPendingUpgrade; globalThis._gravityPendingUpgrade = null; return u; } return globalThis._gravityAllocCustom(new.target); };\n"
        "  globalThis.HTMLElement.prototype = Object.create(ep);\n"
        "  Object.defineProperty(globalThis.HTMLElement.prototype, 'constructor', { value: globalThis.HTMLElement, writable: true, configurable: true });\n"
        "  globalThis.HTMLUnknownElement = function HTMLUnknownElement(){};\n"
        "  globalThis.HTMLUnknownElement.prototype = Object.create(globalThis.HTMLElement.prototype);\n"
        "  Object.defineProperty(globalThis.HTMLUnknownElement.prototype, 'constructor', { value: globalThis.HTMLUnknownElement, writable: true, configurable: true });\n"
        "  class PageTransitionEvent extends Event { constructor(t, o){ super(t, o); this.persisted=!!(o&&o.persisted); } }\n"
        "  Object.defineProperty(PageTransitionEvent.prototype, Symbol.toStringTag, { value: 'PageTransitionEvent', configurable: true });\n"
        "  globalThis.PageTransitionEvent = PageTransitionEvent;\n"
        "  globalThis.TextEncoder = class TextEncoder { encode(s){ return te(String(s)); } };\n"
        "  globalThis.TextDecoder = class TextDecoder { constructor(l){ this.encoding=l||'utf-8'; } decode(u){ return td.call(this, u); } };\n"
        "  globalThis.navigator = { userAgent: 'Gravity/0.1', language: 'en-US' };\n"
        "  globalThis.history = { length: 1, pushState(){}, replaceState(){} };\n"
        "  class HTMLCollection { constructor(){ throw new TypeError('Illegal constructor'); } }\n"
        "  class NodeList { constructor(){ throw new TypeError('Illegal constructor'); } }\n"
        "  globalThis._gravityReportError = function(err, msg, originObj){\n"
        "    let handled = false;\n"
        "    const m = (msg!==undefined&&msg!==null)?String(msg):(err&&err.message?String(err.message):String(err||''));\n"
        "    const realm = (originObj && (typeof originObj==='object'||typeof originObj==='function')) ? (_objRealm.get(originObj) || _objRealm.get(err) || globalThis) : (_objRealm.get(err) || globalThis);\n"
        "    let outErr = err;\n"
        "    if (realm !== globalThis && err && !_objRealm.has(err)) {\n"
        "      const en = err.name || 'Error';\n"
        "      if (typeof realm[en] === 'function') outErr = new realm[en](err.message || m);\n"
        "    }\n"
        "    const ev = new ErrorEvent('error', { message: m, error: outErr, cancelable: true }); ev._fromReportError = true;\n"
        "    const curOnErr = realm.onerror;\n"
        "    if (typeof curOnErr === 'function') {\n"
        "      const lr = _objRealm.get(curOnErr) || realm;\n"
        "      const prevEv = lr._gravityCurEv; lr._gravityCurEv = ev;\n"
        "      try { handled = !!curOnErr.call(realm, m, '', 0, 0, outErr); } catch(e2){ globalThis._gravityReportError(e2, e2&&e2.message, curOnErr); } finally { lr._gravityCurEv = prevEv; }\n"
        "    }\n"
        "    try { realm.dispatchEvent(ev); } catch(_){}\n"
        "    return handled;\n"
        "  };\n"
        "  globalThis.reportError = function(err){ globalThis._gravityReportError(err, (err&&err.message)?String(err.message):String(err||''), err); };\n"
        "  const _nlLen = new WeakMap();\n"
        "  Object.defineProperty(NodeList.prototype, 'length', { get(){ return _nlLen.has(this) ? _nlLen.get(this) : 0; }, configurable: true });\n"
        "  HTMLCollection.prototype.item = function(i){ const f=_hcFetch.get(this); if(!f) throw new TypeError('Illegal invocation'); const a=f(); const idx=i>>>0; return idx<a.length?a[idx]:null; };\n"
        "  HTMLCollection.prototype.namedItem = function(n){ const f=_hcFetch.get(this); if(!f) throw new TypeError('Illegal invocation'); const a=f(); n=String(n); if(!n) return null; for(let i=0;i<a.length;i++){ const e=a[i]; if(e&&e.getAttribute&&(e.getAttribute('id')===n||(e.namespaceURI==='http://www.w3.org/1999/xhtml'&&e.getAttribute('name')===n))) return e; } return null; };\n"
        "  HTMLCollection.prototype[Symbol.iterator] = function*(){ for(let i=0;i<this.length;i++) yield this[i]; };\n"
        "  NodeList.prototype.item = function(i){ const idx=i>>>0; return idx<this.length?this[idx]:null; };\n"
        "  NodeList.prototype.values = Array.prototype.values;\n"
        "  NodeList.prototype.keys = Array.prototype.keys;\n"
        "  NodeList.prototype.entries = Array.prototype.entries;\n"
        "  NodeList.prototype.forEach = Array.prototype.forEach;\n"
        "  NodeList.prototype[Symbol.iterator] = Array.prototype.values;\n"
        "  const wrapColl = arr => { if (!arr) return arr; const o = Object.create(NodeList.prototype); _nlLen.set(o, arr.length); for (let i = 0; i < arr.length; i++) o[i] = arr[i]; return o; };\n"
        "  const _hcFetch = new WeakMap();\n"
        "  const isHtmlNS = e => e && e.namespaceURI === 'http://www.w3.org/1999/xhtml';\n"
        "  const collNamed = (a, n) => { if(!n) return undefined; for(const e of a) if(e&&e.getAttribute&&(e.getAttribute('id')===n||(isHtmlNS(e)&&e.getAttribute('name')===n))) return e; return undefined; };\n"
        "  const collNames = a => { const ns=[]; for(const e of a){ if(!e||!e.getAttribute) continue; const id=e.getAttribute('id'); if(id&&!ns.includes(id)) ns.push(id); if(isHtmlNS(e)){ const nm=e.getAttribute('name'); if(nm&&!ns.includes(nm)) ns.push(nm); } } return ns; };\n"
        "  const makeLiveColl = (fetcher, isNodeList=false) => {\n"
        "    const target = Object.create(isNodeList ? NodeList.prototype : HTMLCollection.prototype);\n"
        "    const isIdxP = p => typeof p === 'string' && /^(0|[1-9]\\d*)$/.test(p) && Number(p) < 4294967295;\n"
        "    const pxy = new Proxy(target, {\n"
        "      get(t, p, r){\n"
        "        if (p === 'length' && r !== pxy) throw new TypeError('Illegal invocation');\n"
        "        if (p === 'length') return fetcher().length;\n"
        "        if (isIdxP(p)) { const a=fetcher(); const idx=Number(p); return idx<a.length?a[idx]:undefined; }\n"
        "        if (typeof p === 'string' && Object.prototype.hasOwnProperty.call(t, p)) return Reflect.get(t, p, r);\n"
        "        if (!isNodeList && typeof p === 'string' && p !== 'item' && p !== 'namedItem') { const el = collNamed(fetcher(), p); if (el !== undefined) return el; }\n"
        "        if (p in t) return Reflect.get(t, p, r);\n"
        "        return undefined;\n"
        "      },\n"
        "      set(t, p, v, r){ if(r !== pxy) { Object.defineProperty(r, p, { value: v, writable: true, enumerable: true, configurable: true }); return true; } if(isIdxP(p) || (!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(fetcher(), p)!==undefined)) return false; return Reflect.set(t, p, v, t); },\n"
        "      deleteProperty(t, p){ if(isIdxP(p) && Number(p)<fetcher().length) return false; if(!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(fetcher(), p)!==undefined) return false; return Reflect.deleteProperty(t, p); },\n"
        "      defineProperty(t, p, d){ if(isIdxP(p) || (!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(fetcher(), p)!==undefined)) return false; return Reflect.defineProperty(t, p, d); },\n"
        "      has(t, p){ if(p==='length'||p==='item'||(!isNodeList&&p==='namedItem')) return true; const a=fetcher(); if(isIdxP(p)) return Number(p)<a.length; if(!isNodeList && typeof p==='string'&&collNamed(a, p)!==undefined) return true; return p in t; },\n"
        "      ownKeys(t){ const a=fetcher(); const ks=[]; for(let i=0;i<a.length;i++) ks.push(String(i)); if(!isNodeList){ for(const nm of collNames(a)) if(!ks.includes(nm)) ks.push(nm); } for(const k of Reflect.ownKeys(t)) if(!ks.includes(k)) ks.push(k); return ks; },\n"
        "      getOwnPropertyDescriptor(t, p){ const a=fetcher(); if(isIdxP(p)&&Number(p)<a.length) return {enumerable:true,configurable:true,writable:false,value:a[Number(p)]}; if(!isNodeList&&typeof p==='string'&&Object.prototype.hasOwnProperty.call(t, p)) return Reflect.getOwnPropertyDescriptor(t,p); if(!isNodeList&&typeof p==='string'&&p!=='item'&&p!=='namedItem'){ const el=collNamed(a,p); if(el!==undefined) return {enumerable:false,configurable:true,writable:false,value:el}; } return Reflect.getOwnPropertyDescriptor(t,p); }\n"
        "    });\n"
        "    if (!isNodeList) _hcFetch.set(pxy, fetcher);\n"
        "    return pxy;\n"
        "  };\n"
        "  const cnCache = new WeakMap(); const chCache = new WeakMap();\n"
        "  const cachedColl = (cache, host, fetcher, isNL) => { let c = cache.get(host); if (!c) { c = makeLiveColl(() => fetcher.call(host), isNL); cache.set(host, c); } return c; };\n"
        "  const origCN = Object.getOwnPropertyDescriptor(ep, 'childNodes');\n"
        "  if (origCN && origCN.get) Object.defineProperty(ep, 'childNodes', { get(){ return cachedColl(cnCache, this, origCN.get, true); }, configurable: true });\n"
        "  const origCh = Object.getOwnPropertyDescriptor(ep, 'children');\n"
        "  if (origCh && origCh.get) Object.defineProperty(ep, 'children', { get(){ return cachedColl(chCache, this, origCh.get, false); }, configurable: true });\n"
        "  const origDCN = Object.getOwnPropertyDescriptor(ddProto, 'childNodes');\n"
        "  if (origDCN && origDCN.get) Object.defineProperty(ddProto, 'childNodes', { get(){ return cachedColl(cnCache, this, origDCN.get, true); }, configurable: true });\n"
        "  const origDCh = Object.getOwnPropertyDescriptor(ddProto, 'children');\n"
        "  if (origDCh && origDCh.get) Object.defineProperty(ddProto, 'children', { get(){ return cachedColl(chCache, this, origDCh.get, false); }, configurable: true });\n"
        "  const origDocCN = Object.getOwnPropertyDescriptor(document, 'childNodes');\n"
        "  if (origDocCN && origDocCN.get) Object.defineProperty(document, 'childNodes', { get(){ return cachedColl(cnCache, this, origDocCN.get, true); }, configurable: true });\n"
        "  const origDocCh = Object.getOwnPropertyDescriptor(document, 'children');\n"
        "  if (origDocCh && origDocCh.get) Object.defineProperty(document, 'children', { get(){ return cachedColl(chCache, this, origDocCh.get, false); }, configurable: true });\n"
        "  globalThis._gravityHTMLCollection = HTMLCollection; globalThis._gravityNodeList = NodeList;\n"
        "  const origQSA = ep.querySelectorAll; const origGTN = ep.getElementsByTagName; const origGTNS = ep.getElementsByTagNameNS;\n"
        "  const matchClasses = (rootEl, qFn, c) => {\n"
        "    const raw = String(c).split(/[\\t\\n\\f\\r ]+/).filter(Boolean);\n"
        "    if (!raw.length) return [];\n"
        "    const d = rootEl.nodeType === 9 ? rootEl : (rootEl.ownerDocument || document);\n"
        "    const quirks = d && d.compatMode === 'BackCompat';\n"
        "    const want = quirks ? raw.map(x => x.toLowerCase()) : raw;\n"
        "    const all = qFn.call(rootEl, '*');\n"
        "    const out = [];\n"
        "    for (let i = 0; i < all.length; i++) {\n"
        "      const e = all[i];\n"
        "      const cv = e && e.getAttribute ? e.getAttribute('class') : null;\n"
        "      if (!cv) continue;\n"
        "      const toks = cv.split(/[\\t\\n\\f\\r ]+/).filter(Boolean).map(t => quirks ? t.toLowerCase() : t);\n"
        "      if (want.every(w => toks.includes(w))) out.push(e);\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  ep.querySelectorAll = function(s){ return wrapColl(origQSA.call(this, s)); };\n"
        "  ep.getElementsByTagName = function(t){ const s=this, q=String(t); return makeLiveColl(()=>origGTN.call(s, q)); };\n"
        "  ep.getElementsByTagNameNS = function(ns, t){ const s=this, q=String(t); return makeLiveColl(()=>origGTNS.call(s, ns, q)); };\n"
        "  ep.getElementsByClassName = function(c){ const s=this, q=String(c); return makeLiveColl(()=>matchClasses(s, origGTN, q)); };\n"
        "  ep.webkitMatchesSelector = ep.matches;\n"
        "  Object.defineProperty(ep, 'isConnected', { get(){ const r = this.getRootNode({composed: true}); return !!r && r.nodeType === 9; }, configurable: true });\n"
        "  const docProtoMixin = obj => {\n"
        "    const dQA = obj.querySelectorAll; const dTN = obj.getElementsByTagName; const dTNS = obj.getElementsByTagNameNS;\n"
        "    if (dQA) obj.querySelectorAll = function(s){ return wrapColl(dQA.call(this, s)); };\n"
        "    if (dTN) obj.getElementsByTagName = function(t){ const s=this, q=String(t); return makeLiveColl(()=>dTN.call(s, q)); };\n"
        "    if (dTNS) obj.getElementsByTagNameNS = function(ns, t){ const s=this, q=String(t); return makeLiveColl(()=>dTNS.call(s, ns, q)); };\n"
        "    obj.getElementsByClassName = function(c){ const s=this, q=String(c); return makeLiveColl(()=>matchClasses(s, dTN, q)); };\n"
        "    obj.getElementsByName = function(nm){ const s=this; const q=String(nm); return makeLiveColl(()=>Array.from(s.querySelectorAll('[name]')).filter(e=>e.getAttribute('name')===q), true); };\n"
        "  };\n"
        "  docProtoMixin(document); docProtoMixin(ddProto);\n"
        "  globalThis.AbstractRange = class AbstractRange {};\n"
        "})(_gravityElProto, _gravityDetachedDocProto, _gravitySetStyle, _gravityTextEncode, _gravityTextDecode);";
    std::string boot_js;
    boot_js.reserve(kBootPart1Js.size() + kBootPart2Js.size());
    boot_js.append(kBootPart1Js);
    boot_js.append(kBootPart2Js);
    JSValue br = JS_Eval(ctx, boot_js.data(), boot_js.size(), "<gravity-boot>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br)) record_js_exception(vm);
    JS_FreeValue(ctx, br);

    static constexpr std::string_view kBootDomExtrasPart1Js =
        "(function(ep, ddProto){\n"
        "  class Attr extends globalThis.Node {\n"
        "    constructor(n, v=''){ super(); this._isAttr=true; this.name=String(n); this.localName=this.name; this._v=String(v); this.namespaceURI=null; this.prefix=null; this.ownerElement=null; this.specified=true; this._ownerDoc=globalThis.document; Object.defineProperty(this, 'ownerDocument', { get(){ return this.ownerElement ? this.ownerElement.ownerDocument : this._ownerDoc; }, set(od){ this._ownerDoc=od; }, configurable: true }); }\n"
        "    get nodeType(){ return 2; }\n"
        "    get nodeName(){ return this.name; }\n"
        "    get value(){ return this._v; }\n"
        "    set value(v){ this._v = String(v); if (this.ownerElement) { if (this.namespaceURI) this.ownerElement.setAttributeNS(this.namespaceURI, this.name, this._v); else this.ownerElement.setAttribute(this.name, this._v); } }\n"
        "    get nodeValue(){ return this.value; }\n"
        "    set nodeValue(v){ this.value = v === null ? '' : String(v); }\n"
        "    get textContent(){ return this.value; }\n"
        "    set textContent(v){ this.value = v === null ? '' : String(v); }\n"
        "    get parentNode(){ return null; }\n"
        "    get parentElement(){ return null; }\n"
        "    get childNodes(){ return []; }\n"
        "    isSameNode(o){ return this === o; }\n"
        "    isEqualNode(o){ return !!o && o.nodeType===2 && o.name===this.name && o.namespaceURI===this.namespaceURI && o.value===this.value; }\n"
        "    cloneNode(){ const a=new Attr(this.name, this._v); a.localName=this.localName; a.namespaceURI=this.namespaceURI; a.prefix=this.prefix; a._ownerDoc=this.ownerDocument; return a; }\n"
        "    getRootNode(){ return this; }\n"
        "  }\n"
        "  globalThis.Attr = Attr;\n"
        "  const nnmElMap = new WeakMap();\n"
        "  class NamedNodeMap {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    getNamedItem(k){ const el=nnmElMap.get(this); return el?el.getAttributeNode(String(k)):null; }\n"
        "    getNamedItemNS(ns, k){ const el=nnmElMap.get(this); return el?el.getAttributeNodeNS(ns, String(k)):null; }\n"
        "    setNamedItem(a){ const el=nnmElMap.get(this); return el?el.setAttributeNode(a):null; }\n"
        "    setNamedItemNS(a){ const el=nnmElMap.get(this); return el?el.setAttributeNode(a):null; }\n"
        "    removeNamedItem(k){ const el=nnmElMap.get(this); const a=el?el.getAttributeNode(String(k)):null; if(!a) throw new DOMException('NotFoundError','NotFoundError'); return el.removeAttributeNode(a); }\n"
        "    removeNamedItemNS(ns, k){ const el=nnmElMap.get(this); const a=el?el.getAttributeNodeNS(ns, String(k)):null; if(!a) throw new DOMException('NotFoundError','NotFoundError'); return el.removeAttributeNode(a); }\n"
        "    item(i){ const el=nnmElMap.get(this); const a=el?(origAttrsDesc.get.call(el)||[]):[]; const idx=Number(i)>>>0; return idx<a.length?a[idx]:null; }\n"
        "  }\n"
        "  globalThis.NamedNodeMap = NamedNodeMap;\n"
        "  const origAttrsDesc = Object.getOwnPropertyDescriptor(ep, 'attributes');\n"
        "  const nnmCache = new WeakMap();\n"
        "  const attrObjCache = new WeakMap();\n"
        "  const getAttrMap = el => { let m = attrObjCache.get(el); if(!m){ m = new Map(); attrObjCache.set(el, m); } return m; };\n"
        "  const attrKey = a => (a.namespaceURI||'') + '\\0' + (a.localName||a.name);\n"
        "  const syncAttrProps = (dst, src) => { dst._v = src.value; dst.prefix = src.prefix; dst.namespaceURI = src.namespaceURI; dst.localName = src.localName; dst.name = src.name; dst.nodeName = src.name; return dst; };\n"
        "  const wrapAttr = (el, rawAttr) => { if(!rawAttr) return null; const m = getAttrMap(el); const k = attrKey(rawAttr); let c = m.get(k); if(!c){ m.set(k, rawAttr); return rawAttr; } return syncAttrProps(c, rawAttr); };\n"
        "  const oGAN = ep.getAttributeNode, oGANNS = ep.getAttributeNodeNS, oSAN = ep.setAttributeNode, oSANNS = ep.setAttributeNodeNS, oRAN = ep.removeAttributeNode, oRA = ep.removeAttribute, oRANS = ep.removeAttributeNS, oSA = ep.setAttribute, oTA = ep.toggleAttribute;\n"
        "  const detachCachedAttr = (el, matchFn) => { const m = attrObjCache.get(el); if(!m) return; for(const [k, a] of Array.from(m.entries())){ if(matchFn(a)){ a._ownerDoc = el.ownerDocument; a.ownerElement = null; m.delete(k); } } };\n"
        "  ep.setAttribute = function(n, v){ oSA.call(this, n, v); const ln=String(n||''); if(/^on[a-z]/i.test(ln) && (this.namespaceURI==='http://www.w3.org/1999/xhtml'||this.namespaceURI==='http://www.w3.org/2000/svg')){ try{ const evN=ln.toLowerCase(); this[evN]=new Function('event', 'with(this.ownerDocument||document){with(this){'+String(v)+'}}'); }catch(_){} } };\n"
        "  ep.removeAttribute = function(n){ oRA.call(this, n); const target=(this.namespaceURI==='http://www.w3.org/1999/xhtml'&&(!this.ownerDocument||this.ownerDocument.contentType==='text/html'))?String(n).toLowerCase():String(n); detachCachedAttr(this, a => a.name === target); };\n"
        "  ep.removeAttributeNS = function(ns, n){ oRANS.call(this, ns, n); const nsN=(ns===null||ns===undefined||ns==='')?null:String(ns); detachCachedAttr(this, a => (a.namespaceURI||null)===nsN && a.localName===String(n)); };\n"
        "  ep.toggleAttribute = function(n, f){ const r = oTA.call(this, n, f); if(!r){ const target=(this.namespaceURI==='http://www.w3.org/1999/xhtml'&&(!this.ownerDocument||this.ownerDocument.contentType==='text/html'))?String(n).toLowerCase():String(n); detachCachedAttr(this, a => a.name === target); } return r; };\n"
        "  ep.getAttributeNode = function(k){ return wrapAttr(this, oGAN.call(this, k)); };\n"
        "  ep.getAttributeNodeNS = function(ns, k){ return wrapAttr(this, oGANNS.call(this, ns, k)); };\n"
        "  ep.setAttributeNode = function(a){ if(a && a.ownerElement && a.ownerElement !== this) throw new DOMException('InUseAttributeError','InUseAttributeError'); const prev = oSAN.call(this, a); const m = getAttrMap(this); const retPrev = prev ? (m.get(attrKey(prev)) || prev) : null; if(prev){ const cp = m.get(attrKey(prev)); if(cp){ cp._ownerDoc = this.ownerDocument; cp.ownerElement = null; } prev._ownerDoc = this.ownerDocument; prev.ownerElement = null; m.delete(attrKey(prev)); } if(a){ a._ownerDoc = this.ownerDocument; m.set(attrKey(a), a); } return retPrev; };\n"
        "  ep.setAttributeNodeNS = ep.setAttributeNode;\n"
        "  ep.removeAttributeNode = function(a){ const r = oRAN.call(this, a); if(a){ getAttrMap(this).delete(attrKey(a)); a._ownerDoc = this.ownerDocument; a.ownerElement = null; } return a; };\n"
        "  const isSupNnmName = (el, nm) => { if(!nm) return false; if(el.namespaceURI==='http://www.w3.org/1999/xhtml'&&(!el.ownerDocument||el.ownerDocument.contentType==='text/html')) return !/[A-Z]/.test(nm); return true; };\n"
        "  const findFirstNnmAttr = (el, attrs, p) => { if(!isSupNnmName(el, p)) return undefined; for(const a of attrs) if(a.name===p) return a; return undefined; };\n"
        "  if (origAttrsDesc && origAttrsDesc.get) {\n"
        "    Object.defineProperty(ep, 'attributes', {\n"
        "      get(){\n"
        "        const el = this;\n"
        "        let cached = nnmCache.get(el);\n"
        "        if (cached) return cached;\n"
        "        const list = () => (origAttrsDesc.get.call(el) || []).map(a => wrapAttr(el, a));\n"
        "        const target = Object.create(NamedNodeMap.prototype);\n"
        "        nnmElMap.set(target, el);\n"
        "        cached = new Proxy(target, {\n"
        "          get(t, p, r){\n"
        "            if (p === 'length') return list().length;\n"
        "            if (p === Symbol.iterator) return function*(){ for(const a of list()) yield a; };\n"
        "            if (typeof p === 'string' && /^(0|[1-9]\\d*)$/.test(p)) { const a=list(); const idx=Number(p); return idx<a.length?a[idx]:undefined; }\n"
        "            if (p in t) return Reflect.get(t, p, t);\n"
        "            if (typeof p === 'string') return findFirstNnmAttr(el, list(), p);\n"
        "            return undefined;\n"
        "          },\n"
        "          has(t, p){ const a=list(); if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)) return Number(p)<a.length; if(typeof p==='string'&&findFirstNnmAttr(el, a, p)) return true; return p in t; },\n"
        "          ownKeys(t){ const a=list(); const ks=[]; for(let i=0;i<a.length;i++) ks.push(String(i)); for(const attr of a) if(attr.name && isSupNnmName(el, attr.name) && !ks.includes(attr.name)) ks.push(attr.name); return ks; },\n"
        "          getOwnPropertyDescriptor(t, p){ const a=list(); if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)&&Number(p)<a.length) return {enumerable:true,configurable:true,writable:false,value:a[Number(p)]}; if(typeof p==='string'){ const hit=findFirstNnmAttr(el, a, p); if(hit) return {enumerable:false,configurable:true,writable:false,value:hit}; } return Reflect.getOwnPropertyDescriptor(t,p); }\n"
        "        });\n"
        "        nnmElMap.set(cached, el);\n"
        "        nnmCache.set(el, cached);\n"
        "        return cached;\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  const nodeRanges = new WeakMap();\n"
        "  const rangeInfo = new WeakMap();\n"
        "  const regNodeRange = (n, wr) => { if(!n||typeof n!=='object') return; let s=nodeRanges.get(n); if(!s){ s=new Set(); nodeRanges.set(n, s); } s.add(wr); };\n"
        "  const unregNodeRange = (n, wr) => { if(!n||typeof n!=='object') return; const s=nodeRanges.get(n); if(s){ s.delete(wr); if(s.size===0) nodeRanges.delete(n); } };\n"
        "  let _activeRangeCnt = 0;\n"
        "  const trackRange = r => {\n"
        "    let inf = rangeInfo.get(r);\n"
        "    if (!inf) { _activeRangeCnt++; inf = { wr: (typeof WeakRef==='function' ? new WeakRef(r) : { deref:()=>r }), sc: null, ec: null }; rangeInfo.set(r, inf); }\n"
        "    if (inf.sc !== r.startContainer) { if (inf.sc && inf.sc !== r.endContainer) unregNodeRange(inf.sc, inf.wr); inf.sc = r.startContainer; regNodeRange(inf.sc, inf.wr); }\n"
        "    if (inf.ec !== r.endContainer) { if (inf.ec && inf.ec !== r.startContainer) unregNodeRange(inf.ec, inf.wr); inf.ec = r.endContainer; regNodeRange(inf.ec, inf.wr); }\n"
        "  };\n"
        "  const forEachRangeAt = (nodeList, fn) => {\n"
        "    if (!nodeList.length) return;\n"
        "    const seen = new Set();\n"
        "    for (const nd of nodeList) {\n"
        "      const s = nd ? nodeRanges.get(nd) : null;\n"
        "      if (!s) continue;\n"
        "      for (const wr of Array.from(s)) {\n"
        "        const r = wr.deref();\n"
        "        if (!r) { s.delete(wr); continue; }\n"
        "        if (!seen.has(r)) { seen.add(r); fn(r); }\n"
        "      }\n"
        "      if (s.size === 0) nodeRanges.delete(nd);\n"
        "    }\n"
        "  };\n"
        "  const collectSubtreeContainers = (root, out) => { const stk=[root]; while(stk.length){ const n=stk.pop(); if(nodeRanges.has(n)) out.push(n); for(let c=n.firstChild;c;c=c.nextSibling) stk.push(c); } };\n"
        "  const nodeLen = n => (n.nodeType===3||n.nodeType===4||n.nodeType===7||n.nodeType===8)?(n.data||'').length:(n.nodeType===2?0:(n.childNodes||[]).length);\n"
        "  const treePath = n => { const p=[]; let c=n; while(c){ p.unshift(c); c=c.parentNode; } return p; };\n"
        "  const childIdx = (p, c) => { let i=0; for(let k=p.firstChild;k;k=k.nextSibling,i++) if(k===c) return i; return -1; };\n"
        "  const cmpBP = (c1, o1, c2, o2) => {\n"
        "    if (c1 === c2) return o1 < o2 ? -1 : (o1 > o2 ? 1 : 0);\n"
        "    const p1 = treePath(c1), p2 = treePath(c2);\n"
        "    if (p1[0] !== p2[0]) return 0;\n"
        "    let i=0; while(i<p1.length && i<p2.length && p1[i]===p2[i]) i++;\n"
        "    if (i===p1.length) { const idx = childIdx(c1, p2[i]); return o1 <= idx ? -1 : 1; }\n"
        "    if (i===p2.length) { const idx = childIdx(c2, p1[i]); return idx < o2 ? -1 : 1; }\n"
        "    return childIdx(p1[i-1], p1[i]) < childIdx(p1[i-1], p2[i]) ? -1 : 1;\n"
        "  };\n"
        "  const isIncDesc = (n, root) => { let c=n; while(c){ if(c===root) return true; c=c.parentNode; } return false; };\n"
        "  const rangeOp = (rng, mode) => {\n"
        "    const doc = rng._od(); const frag = mode === 'delete' ? null : doc.createDocumentFragment();\n"
        "    if (rng.collapsed) return frag;\n"
        "    let sc = rng.startContainer, so = rng.startOffset, ec = rng.endContainer, eo = rng.endOffset;\n"
        "    const originalSc = sc, originalSo = so;\n"
        "    const p1Root = treePath(sc), p2Root = treePath(ec);\n"
        "    if (p1Root[0] !== p2Root[0]) { return frag; }\n"
        "    if (sc === ec && (sc.nodeType===3||sc.nodeType===4||sc.nodeType===7||sc.nodeType===8)) {\n"
        "      if (frag) { const c = sc.cloneNode(false); c.data = (sc.data||'').slice(so, eo); frag.appendChild(c); }\n"
        "      if (mode !== 'clone') { sc.replaceData(so, eo - so, ''); }\n"
        "      return frag;\n"
        "    }\n"
        "    const p1 = treePath(sc), p2 = treePath(ec); let ci=0; while(ci<p1.length&&ci<p2.length&&p1[ci]===p2[ci]) ci++;\n"
        "    const common = p1[ci - 1];\n"
        "    const firstPartial = (sc === common) ? null : p1[ci];\n"
        "    const lastPartial = (ec === common) ? null : p2[ci];\n"
        "    const children = Array.from(common.childNodes || []);\n"
        "    const contained = [];\n"
        "    for (let i = 0; i < children.length; i++) {\n"
        "      const ch = children[i];\n"
        "      if (cmpBP(common, i, sc, so) >= 0 && cmpBP(common, i + 1, ec, eo) <= 0) contained.push(ch);\n"
        "    }\n"
        "    if (contained.some(c => c.nodeType === 10)) throw new DOMException('HierarchyRequestError','HierarchyRequestError');\n"
        "    let newNode = common, newOff = 0;\n"
        "    if (mode !== 'clone') {\n"
        "      if (isIncDesc(common, originalSc) && originalSc === sc) { newNode = sc; newOff = so; }\n"
        "      else {\n"
        "        let refNode = originalSc; while (refNode && refNode.parentNode && refNode.parentNode !== common) refNode = refNode.parentNode;\n"
        "        if (originalSc === common) { newNode = common; newOff = originalSo; } else if (refNode && refNode.parentNode === common) { newNode = common; newOff = childIdx(common, refNode) + 1; }\n"
        "      }\n"
        "    }\n"
        "    if (firstPartial) {\n"
        "      if (firstPartial.nodeType===3||firstPartial.nodeType===4||firstPartial.nodeType===7||firstPartial.nodeType===8) {\n"
        "        if (frag) { const c=firstPartial.cloneNode(false); c.data=(firstPartial.data||'').slice(so); frag.appendChild(c); }\n"
        "        if (mode !== 'clone') firstPartial.replaceData(so, (firstPartial.data||'').length - so, '');\n"
        "      } else {\n"
        "        const c = frag ? firstPartial.cloneNode(false) : null; if (frag) frag.appendChild(c);\n"
        "        if (c && c.shadowRoot && firstPartial.shadowRoot && c.shadowRoot.childNodes.length === 0) { for (const scCh of Array.from(firstPartial.shadowRoot.childNodes)) c.shadowRoot.appendChild(scCh.cloneNode(true)); }\n"
        "        const sr = doc.createRange(); sr.setStart(sc, so); sr.setEnd(firstPartial, nodeLen(firstPartial));\n"
        "        const sub = rangeOp(sr, mode); if (c && sub) c.appendChild(sub);\n"
        "      }\n"
        "    }\n"
        "    for (const ch of contained) { if (mode === 'clone') frag.appendChild(ch.cloneNode(true)); else if (mode === 'extract') frag.appendChild(ch); else common.removeChild(ch); }\n"
        "    if (lastPartial) {\n"
        "      if (lastPartial.nodeType===3||lastPartial.nodeType===4||lastPartial.nodeType===7||lastPartial.nodeType===8) {\n"
        "        if (frag) { const c=lastPartial.cloneNode(false); c.data=(lastPartial.data||'').slice(0, eo); frag.appendChild(c); }\n"
        "        if (mode !== 'clone') lastPartial.replaceData(0, eo, '');\n"
        "      } else {\n"
        "        const c = frag ? lastPartial.cloneNode(false) : null; if (frag) frag.appendChild(c);\n"
        "        if (c && c.shadowRoot && lastPartial.shadowRoot && c.shadowRoot.childNodes.length === 0) { for (const scCh of Array.from(lastPartial.shadowRoot.childNodes)) c.shadowRoot.appendChild(scCh.cloneNode(true)); }\n"
        "        const sr = doc.createRange(); sr.setStart(lastPartial, 0); sr.setEnd(ec, eo);\n"
        "        const sub = rangeOp(sr, mode); if (c && sub) c.appendChild(sub);\n"
        "      }\n"
        "    }\n"
        "    if (mode !== 'clone') { rng.setStart(newNode, Math.min(newOff, nodeLen(newNode))); rng.collapse(true); }\n"
        "    return frag;\n"
        "  };\n"
        "  const toUint16 = v => { const n = Number(v); if (!Number.isFinite(n) || n === 0) return 0; const m = Math.trunc(n) % 65536; return m < 0 ? m + 65536 : m; };\n"
        "  class Range extends (globalThis.AbstractRange) {\n"
        "    constructor(doc){ super(); const d=doc||document; this.startContainer=d; this.startOffset=0; this.endContainer=d; this.endOffset=0; trackRange(this); }\n"
        "    get collapsed(){ return this.startContainer===this.endContainer && this.startOffset===this.endOffset; }\n"
        "    get commonAncestorContainer(){ const p1=treePath(this.startContainer), p2=treePath(this.endContainer); let i=0; while(i<p1.length&&i<p2.length&&p1[i]===p2[i]) i++; return i>0?p1[i-1]:this.startContainer; }\n"
        "    _checkNodeOffset(n, o){ if(!n||n.nodeType===10) throw new DOMException('Invalid container','InvalidNodeTypeError'); if(o<0||o>nodeLen(n)) throw new DOMException('Offset out of range','IndexSizeError'); }\n"
        "    setStart(n, o){ o = toUint16(o); this._checkNodeOffset(n, o); this.startContainer=n; this.startOffset=o; if(cmpBP(this.startContainer,this.startOffset,this.endContainer,this.endOffset)>0 || treePath(this.startContainer)[0]!==treePath(this.endContainer)[0]){ this.endContainer=n; this.endOffset=o; } trackRange(this); }\n"
        "    setEnd(n, o){ o = toUint16(o); this._checkNodeOffset(n, o); this.endContainer=n; this.endOffset=o; if(cmpBP(this.startContainer,this.startOffset,this.endContainer,this.endOffset)>0 || treePath(this.startContainer)[0]!==treePath(this.endContainer)[0]){ this.startContainer=n; this.startOffset=o; } trackRange(this); }\n"
        "    _idx(n){ if(!n||!n.parentNode) return -1; return childIdx(n.parentNode, n); }\n"
        "    setStartBefore(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setStart(n.parentNode, this._idx(n)); }\n"
        "    setStartAfter(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setStart(n.parentNode, this._idx(n)+1); }\n"
        "    setEndBefore(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setEnd(n.parentNode, this._idx(n)); }\n"
        "    setEndAfter(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setEnd(n.parentNode, this._idx(n)+1); }\n"
        "    collapse(toStart=false){ if(toStart){ this.endContainer=this.startContainer; this.endOffset=this.startOffset; } else { this.startContainer=this.endContainer; this.startOffset=this.endOffset; } trackRange(this); }\n"
        "    selectNode(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setStartBefore(n); this.setEndAfter(n); }\n"
        "    selectNodeContents(n){ if(!n||n.nodeType===10) throw new DOMException('Doctype','InvalidNodeTypeError'); this.startContainer=n; this.startOffset=0; this.endContainer=n; this.endOffset=nodeLen(n); trackRange(this); }\n"
        "    compareBoundaryPoints(how, sr){ if(arguments.length<2||!sr||typeof sr!=='object'||!('startContainer' in sr)) throw new TypeError(); how = toUint16(how); if(how>3) throw new DOMException('NotSupported','NotSupportedError'); if(treePath(this.startContainer)[0]!==treePath(sr.startContainer)[0]) throw new DOMException('Wrong doc','WrongDocumentError'); if(how===0) return cmpBP(this.startContainer,this.startOffset,sr.startContainer,sr.startOffset); if(how===1) return cmpBP(this.endContainer,this.endOffset,sr.startContainer,sr.startOffset); if(how===2) return cmpBP(this.endContainer,this.endOffset,sr.endContainer,sr.endOffset); return cmpBP(this.startContainer,this.startOffset,sr.endContainer,sr.endOffset); }\n"
        "    comparePoint(n, o){ o=toUint16(o); if(!n||typeof n!=='object'||!n.nodeType) throw new TypeError(); if(treePath(n)[0]!==treePath(this.startContainer)[0]) throw new DOMException('WrongDoc','WrongDocumentError'); this._checkNodeOffset(n,o); if(cmpBP(n,o,this.startContainer,this.startOffset)<0) return -1; if(cmpBP(n,o,this.endContainer,this.endOffset)>0) return 1; return 0; }\n"
        "    isPointInRange(n, o){ if(!n||typeof n!=='object'||!n.nodeType) throw new TypeError(); if(treePath(n)[0]!==treePath(this.startContainer)[0]) return false; return this.comparePoint(n,o)===0; }\n"
        "    intersectsNode(n){ if(!n||typeof n!=='object'||!n.nodeType) throw new TypeError(); if(treePath(n)[0]!==treePath(this.startContainer)[0]) return false; const p=n.parentNode; if(!p) return true; const idx=childIdx(p,n); return cmpBP(p,idx,this.endContainer,this.endOffset)<0 && cmpBP(p,idx+1,this.startContainer,this.startOffset)>0; }\n"
        "    cloneRange(){ const r=new Range(this._od()); r.startContainer=this.startContainer; r.startOffset=this.startOffset; r.endContainer=this.endContainer; r.endOffset=this.endOffset; trackRange(r); return r; }\n"
        "    _od(){ return this.startContainer.nodeType===9 ? this.startContainer : (this.startContainer.ownerDocument||document); }\n"
        "    cloneContents(){ return rangeOp(this, 'clone'); }\n"
        "    deleteContents(){ rangeOp(this, 'delete'); }\n"
        "    extractContents(){ return rangeOp(this, 'extract'); }\n"
        "    insertNode(n){ if(!n) return; if(this.startContainer.nodeType===2) throw new DOMException('HierarchyRequestError','HierarchyRequestError'); if(this.startContainer.nodeType===3){ const right=this.startContainer.splitText(this.startOffset); this.startContainer.parentNode.insertBefore(n, right); } else { const ref=(this.startContainer.childNodes||[])[this.startOffset]||null; this.startContainer.insertBefore(n, ref); } }\n"
        "    surroundContents(np){ if(!np) return; const df=this.extractContents(); if(np.nodeType===1) while(np.firstChild) np.removeChild(np.firstChild); this.insertNode(np); np.appendChild(df); this.selectNode(np); }\n"
        "    detach(){}\n"
        "    getClientRects(){\n"
        "      if (this.collapsed) return [];\n"
        "      let sc = this.startContainer, ec = this.endContainer;\n"
        "      if (!sc || !ec) return [];\n"
        "      let el = (sc.nodeType === 1) ? sc : sc.parentElement;\n"
        "      if (!el) el = (ec.nodeType === 1) ? ec : ec.parentElement;\n"
        "      if (!el || !el.isConnected || !globalThis._gravityNodeRect) return [];\n"
        "      const r = globalThis._gravityNodeRect(el);\n"
        "      return (r && r[2] > 0 && r[3] > 0) ? [new DOMRectReadOnly(r[0], r[1], r[2], r[3])] : [];\n"
        "    }\n"
        "    getBoundingClientRect(){\n"
        "      const rs = this.getClientRects();\n"
        "      if (!rs.length) return new DOMRectReadOnly(0, 0, 0, 0);\n"
        "      let x0 = rs[0].left, y0 = rs[0].top, x1 = rs[0].right, y1 = rs[0].bottom;\n"
        "      for (let i = 1; i < rs.length; i++) { x0 = Math.min(x0, rs[i].left); y0 = Math.min(y0, rs[i].top); x1 = Math.max(x1, rs[i].right); y1 = Math.max(y1, rs[i].bottom); }\n"
        "      return new DOMRectReadOnly(x0, y0, x1 - x0, y1 - y0);\n"
        "    }\n"
        "    expand(unit=''){\n"
        "      const u = String(unit||'word').toLowerCase();\n"
        "      const root = this.startContainer.getRootNode ? this.startContainer.getRootNode() : treePath(this.startContainer)[0];\n"
        "      if (!root) return;\n"
        "      const isDispNone = el => el && el.nodeType === 1 && globalThis.getComputedStyle && globalThis.getComputedStyle(el).display === 'none';\n"
        "      if (root.nodeType === 9 && isDispNone(root.documentElement)) return;\n"
        "      if (u === 'document') {\n"
        "        const top = (root.nodeType === 9) ? (root.body || root.documentElement || root) : root;\n"
        "        this.startContainer = top; this.startOffset = 0; this.endContainer = top; this.endOffset = nodeLen(top); trackRange(this); return;\n"
        "      }\n"
        "      const visTexts = []; let flat = '';\n"
        "      const collect = n => {\n"
        "        if (!n || isDispNone(n)) return;\n"
        "        if (n.nodeType === 3 || n.nodeType === 4) { const s = n.data || ''; if (s.length) { visTexts.push({ node: n, start: flat.length, end: flat.length + s.length }); flat += s; } return; }\n"
        "        for (let c = n.firstChild; c; c = c.nextSibling) collect(c);\n"
        "      };\n"
        "      collect(root.nodeType === 9 ? (root.body || root.documentElement || root) : root);\n"
        "      if (!visTexts.length) return;\n"
        "      let pos = 0, found = false;\n"
        "      for (const t of visTexts) { if (t.node === this.startContainer) { pos = Math.min(t.end, t.start + this.startOffset); found = true; break; } }\n"
        "      if (!found) {\n"
        "        for (const t of visTexts) { if (cmpBP(this.startContainer, this.startOffset, t.node, 0) <= 0) { pos = t.start; found = true; break; } }\n"
        "        if (!found) pos = flat.length;\n"
        "      }\n"
        "      let sPos = pos, ePos = pos;\n"
        "      if (u === 'word') {\n"
        "        const isW = c => /[\\w\\u00C0-\\uFFFF]/.test(c);\n"
        "        let idx = Math.min(pos, Math.max(0, flat.length - 1));\n"
        "        while (idx < flat.length && !isW(flat[idx])) idx++;\n"
        "        if (idx >= flat.length) { idx = Math.max(0, pos - 1); while (idx > 0 && !isW(flat[idx])) idx--; }\n"
        "        if (idx < flat.length && isW(flat[idx])) { sPos = idx; ePos = idx + 1; while (sPos > 0 && isW(flat[sPos - 1])) sPos--; while (ePos < flat.length && isW(flat[ePos])) ePos++; }\n"
        "      } else if (u === 'sentence') {\n"
        "        while (sPos > 0 && !/[.!?\\n]/.test(flat[sPos - 1])) sPos--;\n"
        "        while (sPos < flat.length && /\\s/.test(flat[sPos])) sPos++;\n"
        "        while (ePos < flat.length && !/[.!?\\n]/.test(flat[ePos])) ePos++;\n"
        "        if (ePos < flat.length && /[.!?]/.test(flat[ePos])) ePos++;\n"
        "      } else { sPos = 0; ePos = flat.length; }\n"
        "      let sNode = visTexts[0].node, sOff = 0, eNode = visTexts[visTexts.length - 1].node, eOff = eNode.data.length;\n"
        "      for (const t of visTexts) { if (sPos >= t.start && sPos <= t.end) { sNode = t.node; sOff = sPos - t.start; break; } }\n"
        "      for (const t of visTexts) { if (ePos >= t.start && ePos <= t.end) { eNode = t.node; eOff = ePos - t.start; break; } }\n"
        "      this.setStart(sNode, sOff); this.setEnd(eNode, eOff);\n"
        "    }\n"
        "    toString(){ const sc=this.startContainer, ec=this.endContainer; if(sc.nodeType===2||sc.nodeType===10||ec.nodeType===2||ec.nodeType===10) return ''; if(sc===ec&&(sc.nodeType===3||sc.nodeType===4)) return (sc.data||'').slice(this.startOffset,this.endOffset); if(sc===ec&&this.collapsed) return ''; let out=''; if(sc.nodeType===3||sc.nodeType===4) out+=(sc.data||'').slice(this.startOffset); const root=this.commonAncestorContainer; const walk=n=>{ if(n!==sc&&n!==ec&&(n.nodeType===3||n.nodeType===4)&&cmpBP(n,0,sc,this.startOffset)>=0&&cmpBP(n,nodeLen(n),ec,this.endOffset)<=0){ out+=n.data||''; return; } for(let c=n.firstChild;c;c=c.nextSibling) walk(c); }; walk(root); if(ec.nodeType===3||ec.nodeType===4) out+=(ec.data||'').slice(0,this.endOffset); return out; }\n"
        "  }\n"
        "  Range.START_TO_START=0; Range.START_TO_END=1; Range.END_TO_END=2; Range.END_TO_START=3;\n"
        "  Object.assign(Range.prototype, { START_TO_START:0, START_TO_END:1, END_TO_END:2, END_TO_START:3 });\n"
        "  globalThis.Range = Range;\n"
        "  if (globalThis.getSelection) { globalThis.getSelection().setBaseAndExtent = function(an, ao, fn, fo){ if(!an||!fn||typeof an!=='object'||typeof fn!=='object'||!an.nodeType||!fn.nodeType) throw new TypeError(); ao = toUint16(ao); fo = toUint16(fo); if(an.nodeType===10||fn.nodeType===10) throw new DOMException('InvalidNodeTypeError','InvalidNodeTypeError'); if(ao>nodeLen(an)||fo>nodeLen(fn)) throw new DOMException('IndexSizeError','IndexSizeError'); const r=document.createRange(); if(treePath(an)[0]===treePath(fn)[0]){ if(cmpBP(an,ao,fn,fo)<=0){ r.setStart(an,ao); r.setEnd(fn,fo); } else { r.setStart(fn,fo); r.setEnd(an,ao); } } else { r.startContainer=an; r.startOffset=ao; r.endContainer=fn; r.endOffset=fo; } this._rs=[r]; }; }\n"
        "  const onReplaceData = (node, off, delLen, insLen) => {\n"
        "    forEachRangeAt([node], r => {\n"
        "      if (r.startContainer === node) { if (r.startOffset > off && r.startOffset <= off + delLen) r.startOffset = off; else if (r.startOffset > off + delLen) r.startOffset += insLen - delLen; }\n"
        "      if (r.endContainer === node) { if (r.endOffset > off && r.endOffset <= off + delLen) r.endOffset = off; else if (r.endOffset > off + delLen) r.endOffset += insLen - delLen; }\n"
        "    });\n"
        "  };\n"
        "  globalThis._gravityOnReplaceData = onReplaceData;\n"
        "  const _notifyFrameDetachTree = n => {\n"
        "    if (!n || typeof n !== 'object' || n.nodeType !== 1) return;\n"
        "    const walkF = cur => {\n"
        "      if (!cur || cur.nodeType !== 1) return;\n"
        "      if (cur.localName === 'iframe' || cur.localName === 'frame') {\n"
        "        if (globalThis._gravityNotifyIframeDetach) globalThis._gravityNotifyIframeDetach(cur);\n"
        "        if (cur._gravityCw && cur._gravityCw._gravityAbortNavs) cur._gravityCw._gravityAbortNavs();\n"
        "      }\n"
        "      for (let c = cur.firstChild; c; c = c.nextSibling) walkF(c);\n"
        "    };\n"
        "    walkF(n);\n"
        "  };\n"
        "  const onPreRemove = (parent, child, oldIdx) => {\n"
        "    _notifyFrameDetachTree(child);\n"
        "    if (globalThis._gravityHasNIs && globalThis._gravityOnNodeMove) globalThis._gravityOnNodeMove(child);\n"
        "    if (globalThis._gravityDisconnectOpaqueRanges) globalThis._gravityDisconnectOpaqueRanges(child);\n"
        "    if (_activeRangeCnt === 0) return;\n"
        "    const cList = []; if (nodeRanges.has(parent)) cList.push(parent); collectSubtreeContainers(child, cList);\n"
        "    forEachRangeAt(cList, r => {\n"
        "      if (isIncDesc(r.startContainer, child)) { r.startContainer = parent; r.startOffset = oldIdx; }\n"
        "      else if (r.startContainer === parent && r.startOffset > oldIdx) r.startOffset--;\n"
        "      if (isIncDesc(r.endContainer, child)) { r.endContainer = parent; r.endOffset = oldIdx; }\n"
        "      else if (r.endContainer === parent && r.endOffset > oldIdx) r.endOffset--;\n"
        "      trackRange(r);\n"
        "    });\n"
        "  };\n"
        "  globalThis._gravityOnPreRemove = onPreRemove;\n"
        "  globalThis._gravityOnNormMerge = (parent, keepText, prevLen, adjText, adjIdx) => {\n"
        "    forEachRangeAt([adjText, parent], r => {\n"
        "      if (r.startContainer === adjText) { r.startContainer = keepText; r.startOffset += prevLen; }\n"
        "      else if (r.startContainer === parent && r.startOffset === adjIdx) { r.startContainer = keepText; r.startOffset = prevLen; }\n"
        "      else if (r.startContainer === parent && r.startOffset > adjIdx) r.startOffset--;\n"
        "      if (r.endContainer === adjText) { r.endContainer = keepText; r.endOffset += prevLen; }\n"
        "      else if (r.endContainer === parent && r.endOffset === adjIdx) { r.endContainer = keepText; r.endOffset = prevLen; }\n"
        "      else if (r.endContainer === parent && r.endOffset > adjIdx) r.endOffset--;\n"
        "      trackRange(r);\n"
        "    });\n"
        "  };\n"
        "  const onPreInsert = (parent, node, insIdx, skipRemoveNode=null, sameParentAdj=0) => {\n"
        "    if (_activeRangeCnt === 0 && !globalThis._gravityHasNIs) return;\n"
        "    const isFrag = (node && node.nodeType === 11);\n"
        "    let count = 1;\n"
        "    if (isFrag) {\n"
        "      count = 0; for (let c = node.firstChild; c; c = c.nextSibling) count++;\n"
        "      const chs = Array.from(node.childNodes || []);\n"
        "      for (let k = chs.length - 1; k >= 0; k--) onPreRemove(node, chs[k], k);\n"
        "    } else if (node && node !== skipRemoveNode && node.parentNode) {\n"
        "      const oldP=node.parentNode; const oldI=childIdx(oldP, node); if (oldI >= 0) { const adjI = (oldP === parent) ? (oldI + sameParentAdj) : oldI; if (oldP === parent && adjI < insIdx) insIdx--; onPreRemove(oldP, node, adjI); }\n"
        "    }\n"
        "    if (_activeRangeCnt > 0) {\n"
        "      forEachRangeAt([parent], r => {\n"
        "        if (r.startContainer === parent && r.startOffset > insIdx) r.startOffset += count;\n"
        "        if (r.endContainer === parent && r.endOffset > insIdx) r.endOffset += count;\n"
        "      });\n"
        "    }\n"
        "  };\n"
        "  const origAppD = ep.appendData, origInsD = ep.insertData, origDelD = ep.deleteData, origRepD = ep.replaceData, origSplit = ep.splitText;\n"
        "  ep.appendData = function(d){ if(arguments.length<1) return origAppD.call(this); const s=String(d); const off=(this.data||'').length; onReplaceData(this, off, 0, s.length); return origAppD.call(this, s); };\n"
        "  ep.insertData = function(o, d){ if(arguments.length<2) return origInsD.apply(this, arguments); const s=String(d); const off=o>>>0; const len=(this.data||'').length; if(off<=len) onReplaceData(this, off, 0, s.length); return origInsD.call(this, off, s); };\n"
        "  ep.deleteData = function(o, c){ if(arguments.length<2) return origDelD.apply(this, arguments); const off=o>>>0, cnt=c>>>0; const len=(this.data||'').length; const res=origDelD.call(this, off, cnt); const del=Math.min(cnt, Math.max(0,len-off)); if(off<=len) onReplaceData(this, off, del, 0); return res; };\n"
        "  ep.replaceData = function(o, c, d){ if(arguments.length<3) return origRepD.apply(this, arguments); const s=String(d); const off=o>>>0, cnt=c>>>0; const len=(this.data||'').length; const res=origRepD.call(this, off, cnt, s); const del=Math.min(cnt, Math.max(0,len-off)); if(off<=len) onReplaceData(this, off, del, s.length); return res; };\n"
        "  ep.splitText = function(o){\n"
        "    if(arguments.length<1) return origSplit.call(this);\n"
        "    const off=o>>>0; const len=(this.data||'').length; const p=this.parentNode; const idx=p?childIdx(p,this):-1;\n"
        "    const newNode = origSplit.call(this, off);\n"
        "    if (p) {\n"
        "      forEachRangeAt([this, p], r => {\n"
        "        if (r.startContainer === this && r.startOffset > off) { r.startContainer = newNode; r.startOffset -= off; }\n"
        "        if (r.endContainer === this && r.endOffset > off) { r.endContainer = newNode; r.endOffset -= off; }\n"
        "        if (idx >= 0 && r.startContainer === p && r.startOffset > idx) r.startOffset++;\n"
        "        if (idx >= 0 && r.endContainer === p && r.endOffset > idx) r.endOffset++;\n"
        "        trackRange(r);\n"
        "      });\n"
        "    } else {\n"
        "      onReplaceData(this, off, Math.max(0, len - off), 0);\n"
        "    }\n"
        "    return newNode;\n"
        "  };\n"
        "  const validPreInsert = (parent, node, ref, repOld) => {\n"
        "    const pt = parent.nodeType; if (pt!==9 && pt!==11 && pt!==1) return false;\n"
        "    if (!node || typeof node!=='object' || !node.nodeType || node._isAttr) return false;\n"
        "    if (node.nodeType===9 || (node.contains && node.contains(parent))) return false;\n"
        "    if (ref !== undefined && ref !== null && ref.parentNode !== parent) return false;\n"
        "    if (node.nodeType===10 && pt!==9) return false;\n"
        "    if (pt===9) {\n"
        "      const chs = Array.from(node.nodeType===11 ? (node.childNodes||[]) : [node]);\n"
        "      let elCnt=0, dtCnt=0, sawEl=false; for(const c of chs){ if(c.nodeType===3) return false; if(c.nodeType===1){ elCnt++; sawEl=true; } if(c.nodeType===10){ dtCnt++; if(sawEl) return false; } }\n"
        "      if (elCnt > 1 || dtCnt > 1) return false;\n"
        "      const pCh = Array.from(parent.childNodes||[]); let rIdx = ref ? childIdx(parent, ref) : pCh.length;\n"
        "      if (elCnt > 0) { for(let i=0;i<pCh.length;i++){ const c=pCh[i]; if(c!==node&&c!==repOld){ if(c.nodeType===1) return false; if(i>=rIdx&&c.nodeType===10) return false; } } }\n"
        "      if (dtCnt > 0) { for(let i=0;i<pCh.length;i++){ const c=pCh[i]; if(c!==node&&c!==repOld){ if(c.nodeType===10) return false; if(i<rIdx&&c.nodeType===1) return false; } } }\n"
        "    }\n"
        "    return true;\n"
        "  };\n"
        "  const _clearNonceRec = r => { if(!r||typeof r!=='object'||(r.nodeType!==1&&r.nodeType!==11)) return; if(r.nodeType===1&&r.hasAttributeNS&&r.hasAttributeNS(null,'nonce')) r.setAttributeNS(null,'nonce',''); for(let c=r.firstChild;c;c=c.nextSibling) _clearNonceRec(c); };\n"
        "  const _hasSubFrame = r => r && (r.nodeType === 1 || r.nodeType === 11) && (r.localName === 'iframe' || r.localName === 'frame' || (r.firstElementChild && r.querySelector && !!r.querySelector('iframe,frame')));\n"
        "  const ihDesc = Object.getOwnPropertyDescriptor(ep, 'innerHTML');\n"
        "  if (ihDesc && ihDesc.set) Object.defineProperty(ep, 'innerHTML', { get: ihDesc.get, set(v){ if(globalThis._gravityHasOpaqueRanges && globalThis._gravityDisconnectOpaqueRanges){ for(let c=this.firstChild;c;c=c.nextSibling) globalThis._gravityDisconnectOpaqueRanges(c); } const _hadSt=(this.tagName==='STYLE'||_isOrHasStyle(this)); ihDesc.set.call(this, v); if(_hadSt||String(v||'').toLowerCase().indexOf('<style')>=0) globalThis._gravityStyleTextVer=(globalThis._gravityStyleTextVer||0)+1; if(this.isConnected && globalThis._gravitySyncIds) globalThis._gravitySyncIds(); }, configurable: true });\n"
        "  const _clearRemovedFocus = n => {\n"
        "    if (!n || typeof n !== 'object') return;\n"
        "    const ae = globalThis._gravityRawActiveElement ? globalThis._gravityRawActiveElement() : (globalThis.document && globalThis.document.activeElement);\n"
        "    if (!ae || ae === globalThis.document.body || ae === globalThis.document.documentElement) return;\n"
        "    let cur = ae;\n"
        "    while (cur) {\n"
        "      if (cur === n) { if (globalThis._gravityClearFocus) globalThis._gravityClearFocus(); return; }\n"
        "      cur = cur.parentNode || cur.host;\n"
        "    }\n"
        "  };\n"
        "  const _childCountFast = p => { let n = 0; for (let c = p.firstChild; c; c = c.nextSibling) n++; return n; };\n"
        "  const _isOrHasStyle = n => !!n && (n.tagName === 'STYLE' || n.nodeType === 11 || (n.nodeType === 1 && n.firstChild && n.querySelector && n.querySelector('style')));\n"
        "  const _bumpStyleIfRel = (par, a, b) => { if ((par && par.tagName === 'STYLE') || _isOrHasStyle(a) || _isOrHasStyle(b)) globalThis._gravityStyleTextVer = (globalThis._gravityStyleTextVer || 0) + 1; };\n"
        "  const hookMut = (obj) => {\n"
        "    const oAC = obj.appendChild, oRC = obj.removeChild, oIB = obj.insertBefore, oRpC = obj.replaceChild, oRem = obj.remove;\n"
        "    const idsOf = n => { const out = []; if (!n || n.nodeType === 3 || n.nodeType === 8) return out; if (n.nodeType === 1) { const i = n.getAttribute('id'); if (i) out.push(i); } if ((n.nodeType === 1 || n.nodeType === 11) && n.firstChild && n.querySelectorAll) { for (const e of n.querySelectorAll('[id]')) out.push(e.getAttribute('id')); } return out; };\n"
        "    const bindIds = ids => { if (globalThis._gravityBindId) for (const i of ids) globalThis._gravityBindId(i); };\n"
        "    obj.appendChild = function(n){ if(!validPreInsert(this, n, null, null)) return oAC.call(this, n); _clearRemovedFocus(n); if(_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges){ const idx=_activeRangeCnt>0?_childCountFast(this):0; onPreInsert(this, n, idx); } const ids=idsOf(n); const r=oAC.call(this, n); _bumpStyleIfRel(this, n, null); if(this.isConnected){ _clearNonceRec(n); bindIds(ids); } if(globalThis._gravitySyncFrames && _hasSubFrame(n)) globalThis._gravitySyncFrames(); return r; };\n"
        "    obj.insertBefore = function(n, ref){ if(arguments.length<2||!validPreInsert(this, n, ref, null)) return oIB.apply(this, arguments); _clearRemovedFocus(n); if(_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges){ const idx=ref?childIdx(this, ref):_childCountFast(this); if(idx>=0) onPreInsert(this, n, idx); } const ids=idsOf(n); const r=oIB.call(this, n, ref); _bumpStyleIfRel(this, n, null); if(this.isConnected){ _clearNonceRec(n); bindIds(ids); } if(globalThis._gravitySyncFrames && _hasSubFrame(n)) globalThis._gravitySyncFrames(); return r; };\n"
        "    obj.removeChild = function(n){ if(_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges){ const idx=childIdx(this, n); if(idx>=0){ _clearRemovedFocus(n); onPreRemove(this, n, idx); } } else { _clearRemovedFocus(n); _notifyFrameDetachTree(n); } const r=oRC.call(this, n); _bumpStyleIfRel(this, n, null); if(globalThis._gravitySyncFrames && _hasSubFrame(n)) globalThis._gravitySyncFrames(); return r; };\n"
        "    obj.replaceChild = function(n, oldC){ if(arguments.length<2||!oldC||oldC.parentNode!==this||!validPreInsert(this, n, oldC.nextSibling, oldC)) return oRpC.apply(this, arguments); _clearRemovedFocus(oldC); _clearRemovedFocus(n); const idx=childIdx(this, oldC); if(idx>=0){ if(n===oldC){ onPreRemove(this, oldC, idx); forEachRangeAt([this], r=>{ if(r.startContainer===this&&r.startOffset>idx) r.startOffset++; if(r.endContainer===this&&r.endOffset>idx) r.endOffset++; }); } else { const nAfter=(n.parentNode===this&&childIdx(this,n)>idx)?-1:0; onPreRemove(this, oldC, idx); onPreInsert(this, n, idx, oldC, nAfter); } } const r=oRpC.call(this, n, oldC); _bumpStyleIfRel(this, n, oldC); if(this.isConnected) _clearNonceRec(n); if(globalThis._gravitySyncFrames && (_hasSubFrame(n)||_hasSubFrame(oldC))) globalThis._gravitySyncFrames(); return r; };\n"
        "    if (oRem) obj.remove = function(){ const p=this.parentNode; _clearRemovedFocus(this); if(p && (_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges)){ const idx=childIdx(p, this); if(idx>=0) onPreRemove(p, this, idx); } else { if(p) _notifyFrameDetachTree(this); if(!p && globalThis._gravityHasOpaqueRanges && globalThis._gravityDisconnectOpaqueRanges){ globalThis._gravityDisconnectOpaqueRanges(this); } } const r=oRem.call(this); _bumpStyleIfRel(p, this, null); if(globalThis._gravitySyncFrames && _hasSubFrame(this)) globalThis._gravitySyncFrames(); return r; };\n"
        "  };\n"
        "  hookMut(ep); hookMut(ddProto); hookMut(document);\n";
    static constexpr std::string_view kBootDomExtrasPart2Js =
        "  const _wrapAdopt = d => { const o=d.adoptNode; if(o) d.adoptNode = function(n){ if(globalThis._gravityDisconnectOpaqueRanges) globalThis._gravityDisconnectOpaqueRanges(n); return o.call(this, n); }; };\n"
        "  _wrapAdopt(document); _wrapAdopt(ddProto);\n"
        "  const toNodes = (ctxNode, args) => {\n"
        "    const d = (ctxNode && ctxNode.nodeType===9) ? ctxNode : ((ctxNode && ctxNode.ownerDocument) || document);\n"
        "    const frag = d.createDocumentFragment();\n"
        "    for (const a of args) frag.appendChild((typeof a === 'object' && a !== null && a.nodeType) ? a : d.createTextNode(String(a)));\n"
        "    return frag;\n"
        "  };\n"
        "  const ensureNoCycle = (parent, args) => {\n"
        "    for (const a of args) {\n"
        "      if (a && typeof a === 'object' && a.nodeType) {\n"
        "        if (a.nodeType === 9 || (a.contains && a.contains(parent))) {\n"
        "          throw new DOMException('HierarchyRequestError','HierarchyRequestError');\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "  const viablePrev = (ctxNode, args) => { const s=new Set(args.filter(x=>x&&typeof x==='object')); let p=ctxNode.previousSibling; while(p&&s.has(p)) p=p.previousSibling; return p; };\n"
        "  const viableNext = (ctxNode, args) => { const s=new Set(args.filter(x=>x&&typeof x==='object')); let n=ctxNode.nextSibling; while(n&&s.has(n)) n=n.nextSibling; return n; };\n"
        "  ep.append = function(...a){ ensureNoCycle(this, a); const f=toNodes(this, a); this.appendChild(f); };\n"
        "  ep.prepend = function(...a){ ensureNoCycle(this, a); const f=toNodes(this, a); const first=this.firstChild; this.insertBefore(f, first); };\n"
        "  ep.replaceChildren = function(...a){ ensureNoCycle(this, a); const d=(this.nodeType===9)?this:(this.ownerDocument||document); const args=a.map(x=>(typeof x==='object'&&x!==null&&x.nodeType)?x:d.createTextNode(String(x))); if(_activeRangeCnt>0||globalThis._gravityHasNIs){ const oldCh=Array.from(this.childNodes||[]); for(const x of args){ if(x.nodeType!==11&&x.parentNode){ const op=x.parentNode; const oi=childIdx(op,x); if(oi>=0) onPreRemove(op,x,oi); } } for(let k=oldCh.length-1;k>=0;k--) onPreRemove(this,oldCh[k],k); } globalThis._gravityNativeReplaceChildren(this, args); };\n"
        "  ep.moveBefore = function(node, child){ if(arguments.length<2) throw new TypeError('moveBefore requires 2 arguments'); if(!node||typeof node!=='object'||!node.nodeType||node._isAttr) throw new TypeError('moveBefore requires Node'); if(child!==null&&child!==undefined&&(typeof child!=='object'||!child.nodeType||child._isAttr)) throw new TypeError('moveBefore ref is not a Node'); const d1=(this.nodeType===9)?this:(this.ownerDocument||document); const d2=(node.nodeType===9)?node:(node.ownerDocument||document); const sr1=this.getRootNode?this.getRootNode({composed:true}):d1; const sr2=node.getRootNode?node.getRootNode({composed:true}):d2; if(d1!==d2||sr1!==sr2||node.nodeType===9||node.nodeType===11||(node.contains&&node.contains(this))) throw new DOMException('HierarchyRequestError','HierarchyRequestError'); if(!node.parentNode) throw new DOMException('HierarchyRequestError','HierarchyRequestError'); if(child!==null&&child!==undefined&&child.parentNode!==this) throw new DOMException('NotFoundError','NotFoundError'); if(node.localName==='option'&&this.localName!=='select'&&this.localName!=='optgroup') node._wasSelected=!!node.selected; const oldP=node.parentNode; const oldI=childIdx(oldP,node); if(globalThis._gravityOnNodeMove) globalThis._gravityOnNodeMove(node); let refIdx = child ? childIdx(this, child) : (this.childNodes||[]).length; if(oldP===this&&oldI>=0&&oldI<refIdx) refIdx--; onPreRemove(oldP,node,oldI); globalThis._gravityNativeMoveBefore(this, node, child===undefined?null:child); if(globalThis._gravitySyncIds) globalThis._gravitySyncIds(); };\n"
        "  ep.before = function(...a){ const p=this.parentNode; if(!p) return; ensureNoCycle(p, a); const s=new Set(a.filter(x=>x&&typeof x==='object')); const vpCands=[]; let prevC=this.previousSibling; while(prevC){ if(!s.has(prevC)) vpCands.push(prevC); prevC=prevC.previousSibling; } const f=toNodes(this, a); const vp=vpCands.find(x=>x.parentNode===p)||null; const ref=vp?vp.nextSibling:p.firstChild; if(f.firstChild) p.insertBefore(f, ref); };\n"
        "  ep.after = function(...a){ const p=this.parentNode; if(!p) return; ensureNoCycle(p, a); const s=new Set(a.filter(x=>x&&typeof x==='object')); const vnCands=[]; let nxtC=this.nextSibling; while(nxtC){ if(!s.has(nxtC)) vnCands.push(nxtC); nxtC=nxtC.nextSibling; } const f=toNodes(this, a); const vn=vnCands.find(x=>x.parentNode===p)||null; if(f.firstChild) p.insertBefore(f, vn); };\n"
        "  ep.replaceWith = function(...a){ const p=this.parentNode; if(!p) return; ensureNoCycle(p, a); const s=new Set(a.filter(x=>x&&typeof x==='object')); const vnCands=[]; let nxtC=this.nextSibling; while(nxtC){ if(!s.has(nxtC)) vnCands.push(nxtC); nxtC=nxtC.nextSibling; } const f=toNodes(this, a); const vn=vnCands.find(x=>x.parentNode===p)||null; if(this.parentNode===p) p.removeChild(this); if(f.firstChild) p.insertBefore(f, vn); };\n"
        "  ddProto.append = ep.append; ddProto.prepend = ep.prepend; ddProto.replaceChildren = ep.replaceChildren; ddProto.moveBefore = ep.moveBefore;\n"
        "  document.append = ep.append; document.prepend = ep.prepend; document.replaceChildren = ep.replaceChildren; document.moveBefore = ep.moveBefore;\n"
        "  const _makeRuleList = (arr) => { const a = arr || []; if (!a.item) a.item = function(i){ return (i>=0&&i<this.length)?this[i]:null; }; return a; };\n"
        "  class CSSRule { constructor(){ this.type=0; this.cssText=''; this._parent=null; } }\n"
        "  const _CSS_RULE_TYPES = { STYLE_RULE:1, CHARSET_RULE:2, IMPORT_RULE:3, MEDIA_RULE:4, FONT_FACE_RULE:5, PAGE_RULE:6, KEYFRAMES_RULE:7, KEYFRAME_RULE:8, NAMESPACE_RULE:10, SUPPORTS_RULE:12 };\n"
        "  Object.assign(CSSRule, _CSS_RULE_TYPES); Object.assign(CSSRule.prototype, _CSS_RULE_TYPES);\n"
        "  const _POS_TRY_PROPS = new Set(['margin','margin-top','margin-right','margin-bottom','margin-left','margin-block','margin-block-start','margin-block-end','margin-inline','margin-inline-start','margin-inline-end','inset','inset-block','inset-block-start','inset-block-end','inset-inline','inset-inline-start','inset-inline-end','top','right','bottom','left','width','height','min-width','min-height','max-width','max-height','block-size','inline-size','min-block-size','min-inline-size','max-block-size','max-inline-size','align-self','justify-self','place-self','position-anchor','position-area']);\n"
        "  const _KF_BAD_PROPS = new Set(['animation','animation-name','animation-duration','animation-delay','animation-iteration-count','animation-direction','animation-fill-mode','animation-play-state','animation-timeline','animation-range','animation-range-start','animation-range-end','all']);\n"
        "  const _PAGE_BAD_PROPS = new Set(['display','position','float','clear','all','z-index','top','right','bottom','left','inset','inset-block','inset-block-start','inset-block-end','inset-inline','inset-inline-start','inset-inline-end','flex','flex-direction','flex-wrap','flex-flow','flex-grow','flex-shrink','flex-basis','grid','grid-template','grid-template-rows','grid-template-columns','grid-template-areas','grid-auto-rows','grid-auto-columns','grid-auto-flow','grid-area','grid-row','grid-row-start','grid-row-end','grid-column','grid-column-start','grid-column-end','align-items','align-content','justify-items','justify-content','place-items','place-content']);\n"
        "  const _allowDeclInFilter = (flt, pk, rawPrio) => {\n"
        "    if (!pk) return false;\n"
        "    if (flt === 'pos-try') return !rawPrio && !pk.startsWith('--') && _POS_TRY_PROPS.has(pk);\n"
        "    if (flt === 'keyframe') return !_KF_BAD_PROPS.has(pk);\n"
        "    if (flt === 'page') return !_PAGE_BAD_PROPS.has(pk);\n"
        "    return true;\n"
        "  };\n"
        "  const _REFERRER_POLICIES = new Set(['no-referrer','no-referrer-when-downgrade','same-origin','origin','strict-origin','origin-when-cross-origin','strict-origin-when-cross-origin','unsafe-url']);\n"
        "  const _parseCssUrlCall = (ins) => {\n"
        "    const s = String(ins||'').trim(); if (!s) return null;\n"
        "    const readStr = (str, i) => { if (i>=str.length||(str[i]!=='\"'&&str[i]!==\"'\")) return null; const q=str[i++]; let out=''; while(i<str.length){ const c=str[i]; if(c==='\\\\'){ if(i+1<str.length){ out+=str[i+1]; i+=2; continue; } return null; } if(c===q) return {val:out,next:i+1}; out+=c; i++; } return null; };\n"
        "    const readPar = (str, i) => { if (str[i]!=='(') return null; let d=1,j=i+1,q=null; while(j<str.length&&d>0){ const c=str[j]; if(q){ if(c==='\\\\'){j+=2;continue;} if(c===q) q=null; } else { if(c==='\"'||c===\"'\") q=c; else if(c==='(') d++; else if(c===')') d--; } j++; } if(d!==0) return null; return {inner:str.slice(i+1,j-1).trim(),next:j}; };\n"
        "    let href='', pos=0, quoted=false;\n"
        "    if (s[0]==='\"'||s[0]===\"'\") { const sr=readStr(s,0); if(!sr) return null; href=sr.val; pos=sr.next; quoted=true; }\n"
        "    else { if(/[\\s\"'()]/.test(s)) return null; href=s; pos=s.length; }\n"
        "    while(pos<s.length&&/\\s/.test(s[pos])) pos++;\n"
        "    if (pos<s.length && !quoted) return null;\n"
        "    let co=null, integ=null, rp=null;\n"
        "    while (pos < s.length) {\n"
        "      const p0 = pos; while(pos<s.length && /[a-zA-Z-]/.test(s[pos])) pos++;\n"
        "      const fn = s.slice(p0, pos).toLowerCase();\n"
        "      if (!fn || s[pos]!=='(') return null;\n"
        "      const pr = readPar(s, pos); if (!pr) return null; pos = pr.next;\n"
        "      if (fn==='cross-origin') { if (co!==null) return null; const v=pr.inner.toLowerCase(); if (v!=='anonymous'&&v!=='use-credentials') return null; co=v; }\n"
        "      else if (fn==='integrity') { if (integ!==null) return null; const sr=readStr(pr.inner,0); if (!sr||pr.inner.slice(sr.next).trim()) return null; integ=sr.val; }\n"
        "      else if (fn==='referrer-policy') { if (rp!==null) return null; const v=pr.inner.toLowerCase(); if (!_REFERRER_POLICIES.has(v)) return null; rp=v; }\n"
        "      else return null;\n"
        "      while(pos<s.length&&/\\s/.test(s[pos])) pos++;\n"
        "    }\n"
        "    const mods=[]; if(co!==null) mods.push('cross-origin('+co+')'); if(integ!==null) mods.push('integrity(\"'+integ.replace(/\\\\/g,'\\\\\\\\').replace(/\"/g,'\\\\\"')+'\")'); if(rp!==null) mods.push('referrer-policy('+rp+')');\n"
        "    return { href, mods: mods.join(' ') };\n"
        "  };\n"
        "  const _validateFontFaceSrc = (val) => {\n"
        "    const s = String(val||'').trim(); if (!s) return false;\n"
        "    let pos = 0, any = false;\n"
        "    while (pos < s.length) {\n"
        "      while (pos < s.length && /[\\s,]/.test(s[pos])) pos++;\n"
        "      if (pos >= s.length) break;\n"
        "      if (s.slice(pos, pos+4).toLowerCase() === 'url(') {\n"
        "        let d=1,j=pos+4,q=null; while(j<s.length&&d>0){ const c=s[j]; if(q){if(c==='\\\\'){j+=2;continue;} if(c===q)q=null;}else{if(c==='\"'||c===\"'\")q=c;else if(c==='(')d++;else if(c===')')d--;} j++; }\n"
        "        if (d!==0) return false;\n"
        "        if (!_parseCssUrlCall(s.slice(pos+4, j-1))) return false;\n"
        "        any = true; pos = j;\n"
        "      } else if (s.slice(pos, pos+6).toLowerCase() === 'local(' || s.slice(pos, pos+7).toLowerCase() === 'format(' || s.slice(pos, pos+5).toLowerCase() === 'tech(') {\n"
        "        const op = s.indexOf('(', pos); let d=1,j=op+1,q=null; while(j<s.length&&d>0){ const c=s[j]; if(q){if(c==='\\\\'){j+=2;continue;} if(c===q)q=null;}else{if(c==='\"'||c===\"'\")q=c;else if(c==='(')d++;else if(c===')')d--;} j++; }\n"
        "        if (d!==0) return false; any = true; pos = j;\n"
        "      } else { return false; }\n"
        "    }\n"
        "    return any;\n"
        "  };\n"
        "  const _isDescOnlyDisallowed = v => /(?:^|[^a-zA-Z0-9_-])(?:random|sibling-index|sibling-count)\\(/i.test(String(v || ''));\n"
        "  const _parseDescDecls = (rhs, flt) => {\n"
        "    const s = String(rhs || ''); const m = new Map(); const pr = new Map();\n"
        "    let i = 0, st = 0, d = 0, q = null;\n"
        "    const push = (seg) => {\n"
        "      const t = seg.trim(); if (!t) return;\n"
        "      const ci = t.indexOf(':'); if (ci <= 0) return;\n"
        "      const rawK = t.slice(0, ci).trim(); const k = rawK.startsWith('--') ? rawK : rawK.toLowerCase();\n"
        "      let v = t.slice(ci + 1).trim(); let prio = '';\n"
        "      const im = v.match(/\\s*!\\s*important$/i); if (im) { prio = 'important'; v = v.slice(0, im.index).trim(); }\n"
        "      if (flt && _isDescOnlyDisallowed(v)) return;\n"
        "      if (flt === 'counter-style' && (k === 'negative' || k === 'prefix' || k === 'suffix' || k === 'symbols') && /gradient\\(/i.test(v)) return;\n"
        "      if (flt === 'font-face' && k === 'src' && !_validateFontFaceSrc(v)) return;\n"
        "      if (!_allowDeclInFilter(flt, k, prio)) return;\n"
        "      m.set(k, v); pr.set(k, prio);\n"
        "    };\n"
        "    while (i < s.length) {\n"
        "      const c = s[i];\n"
        "      if (q) { if (c === '\\\\') { i += 2; continue; } if (c === q) q = null; }\n"
        "      else if (c === '\"' || c === \"'\") q = c;\n"
        "      else if (c === '(' || c === '[') d++;\n"
        "      else if ((c === ')' || c === ']') && d > 0) d--;\n"
        "      else if (d === 0 && c === ';') { push(s.slice(st, i)); st = i + 1; }\n"
        "      i++;\n"
        "    }\n"
        "    push(s.slice(st));\n"
        "    return [m, pr];\n"
        "  };\n"
        "  const _filterRuleDecls = (rhs, flt) => {\n"
        "    const isDesc = (flt === 'page' || flt === 'font-face' || flt === 'font-palette-values' || flt === 'counter-style' || flt === 'font-feature-values');\n"
        "    const [m, pr] = isDesc ? _parseDescDecls(rhs || '', flt) : globalThis._gravityParseDeclsMap(rhs || '');\n"
        "    const out = [];\n"
        "    for (const [k, val] of m.entries()) { const prio = pr.get(k) || ''; if (!isDesc && flt === 'font-face' && k === 'src' && !_validateFontFaceSrc(val)) continue; if (!isDesc && !_allowDeclInFilter(flt, k, prio)) continue; out.push(k + ': ' + val + (prio ? ' !' + prio : '') + ';'); }\n"
        "    return out.join(' ');\n"
        "  };\n"
        "  const _prependAmpIfRel = (sel) => {\n"
        "    const out=[]; let q=null, pd=0, bd=0, start=0;\n"
        "    const pushSeg = (seg) => { const t=seg.trim(); if(!t) return; out.push(/^[>+~]/.test(t) ? ('& ' + t) : t); };\n"
        "    for(let i=0;i<sel.length;i++){ const c=sel[i]; if(q){ if(c==='\\\\'){i++;continue;} if(c===q) q=null; } else if(c==='\"'||c===\"'\"){ q=c; } else if(c==='(') pd++; else if(c===')'&&pd>0) pd--; else if(c==='[') bd++; else if(c===']'&&bd>0) bd--; else if(pd===0&&bd===0&&c===','){ pushSeg(sel.slice(start,i)); start=i+1; } }\n"
        "    pushSeg(sel.slice(start)); return out.join(', ');\n"
        "  };\n"
        "  const _makeRuleStyle = (rule) => {\n"
        "    const base = {\n"
        "      get cssText(){ return rule._rhs || ''; },\n"
        "      set cssText(v){ rule._rhs = _filterRuleDecls(String(v||''), rule._declFilter||''); if(rule._rebuildSelf) rule._rebuildSelf(); if(rule._parent&&rule._parent._onMutate) rule._parent._onMutate(); },\n"
        "      getPropertyValue(prop){\n"
        "        const rawPk = String(prop||'').trim();\n"
        "        const pk = rawPk.startsWith('--') ? rawPk : rawPk.toLowerCase();\n"
        "        const [m] = globalThis._gravityParseDeclsMap(rule._rhs || '');\n"
        "        if (m.has(pk)) return m.get(pk);\n"
        "        if (!pk.startsWith('--')) {\n"
        "          const kw = new Set(['inherit','initial','unset','revert','revert-layer','revert-rule']);\n"
        "          const chk = sh => (m.has(sh) && kw.has(m.get(sh).toLowerCase())) ? m.get(sh) : null;\n"
        "          if (pk.startsWith('border')) {\n"
        "            let v = chk('border'); if (v !== null) return v;\n"
        "            for (const s of ['top','right','bottom','left']) { if (pk.startsWith('border-' + s)) { v = chk('border-' + s); if (v !== null) return v; } }\n"
        "            for (const k of ['width','style','color']) { if (pk.endsWith('-' + k)) { v = chk('border-' + k); if (v !== null) return v; } }\n"
        "          }\n"
        "          if (pk.startsWith('margin-')) { const v = chk('margin'); if (v !== null) return v; }\n"
        "          if (pk.startsWith('padding-')) { const v = chk('padding'); if (v !== null) return v; }\n"
        "          if (pk === 'animation-name' && m.has('animation') && _allowDeclInFilter(rule._declFilter||'', 'animation-name', '')) { const av = m.get('animation').trim().split(/\\s+/); if (av.length === 1 && (av[0].toLowerCase() === 'none' || !/^\\d/.test(av[0]))) return av[0]; }\n"
        "        }\n"
        "        return '';\n"
        "      },\n"
        "      setProperty(p,v,prio=''){\n"
        "        const rawPk = String(p||'').trim(); const pk = rawPk.startsWith('--') ? rawPk : rawPk.toLowerCase();\n"
        "        const prioS = String(prio||'').trim().toLowerCase();\n"
        "        if (!_allowDeclInFilter(rule._declFilter||'', pk, prioS)) return;\n"
        "        const [m, pr] = globalThis._gravityParseDeclsMap(rule._rhs||'');\n"
        "        m.set(pk, String(v==null?'':v)); pr.set(pk, prioS);\n"
        "        const out=[]; for(const [k,val] of m.entries()){ const pe=pr.get(k)||''; out.push(k+': '+val+(pe?' !'+pe:'')+';'); }\n"
        "        rule._rhs=out.join(' '); if(rule._rebuildSelf) rule._rebuildSelf(); if(rule._parent&&rule._parent._onMutate) rule._parent._onMutate();\n"
        "      },\n"
        "      removeProperty(p){ const rawPk=String(p||'').trim(); const pk=rawPk.startsWith('--')?rawPk:rawPk.toLowerCase(); const [m,pr]=globalThis._gravityParseDeclsMap(rule._rhs||''); const prev=m.get(pk)||''; m.delete(pk); const out=[]; for(const [k,val] of m.entries()){ const pe=pr.get(k)||''; out.push(k+': '+val+(pe?' !'+pe:'')+';'); } rule._rhs=out.join(' '); if(rule._rebuildSelf) rule._rebuildSelf(); if(rule._parent&&rule._parent._onMutate) rule._parent._onMutate(); return prev; }\n"
        "    };\n"
        "    return new Proxy(base, {\n"
        "      get(t, p){ if (typeof p !== 'string') return Reflect.get(t, p); if (p in t) return t[p]; return t.getPropertyValue(p.replace(/[A-Z]/g, m => '-' + m.toLowerCase())); },\n"
        "      set(t, p, v){ if (typeof p === 'string' && !(p in t)) { t.setProperty(p.replace(/[A-Z]/g, m => '-' + m.toLowerCase()), v); return true; } return Reflect.set(t, p, v); }\n"
        "    });\n"
        "  };\n"
        "  class CSSStyleRule extends CSSRule { constructor(sel,rhs,txt,rules,inNested=0){ super(); this.type=1; this._sel=sel; this._rhs=rhs||''; this._rules=_makeRuleList(rules); this._inNested=inNested|0; for(const cr of this._rules){ if(cr) cr._parent=this; } this.cssText=txt; this.style=_makeRuleStyle(this); } get selectorText(){ return this._sel; } set selectorText(v){ const nsSet=this._nsSet||null; const raw=String(v||''); const c=CSSStyleSheet._canonicalizeWithNs(raw, this._inNested, nsSet); if(c===null) return; this._sel=c; this._rebuildSelf(); if(this._parent&&this._parent._onMutate) this._parent._onMutate(); } get cssRules(){ return this._rules; } _rebuildSelf(){ const parts=[]; if(this._rhs) parts.push(this._rhs); for(const cr of this._rules){ if(cr&&cr.cssText) parts.push(cr.cssText); } this.cssText=parts.length?(this._sel+' { '+parts.join(' ')+' }'):(this._sel+' { }'); } _onMutate(){ this._rebuildSelf(); if(this._parent&&this._parent._onMutate) this._parent._onMutate(); } insertRule(r,idx){ const i=(idx===undefined)?0:(idx|0); if(i<0||i>this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); const p=CSSStyleSheet._parseRuleStr(r,true,2,this._nsSet||null); if(p) p._parent=this; this._rules.splice(i,0,p); this._onMutate(); return i; } deleteRule(idx){ const i=idx|0; if(i<0||i>=this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); this._rules.splice(i,1); this._onMutate(); } }\n"
        "  class CSSGroupingRule extends CSSRule { constructor(txt,rules,inNested=0){ super(); this.cssText=txt; this._rules=_makeRuleList(rules); this._inNested=inNested|0; for(const cr of this._rules){ if(cr) cr._parent=this; } } get cssRules(){ return this._rules; } _rebuildCssText(){ const b=this._rules.map(r=>r.cssText||'').join('\\n'); if(this instanceof CSSLayerBlockRule) return (this.name?'@layer '+this.name:'@layer')+' {\\n'+b+'\\n}'; if(this instanceof CSSScopeRule){ const h='@scope'+(this.start?' ('+this.start+')':'')+(this.end?' to ('+this.end+')':''); return this._rules.length ? (h+' {\\n'+this._rules.map(r=>'  '+(r.cssText||'')).join('\\n')+'\\n}') : (h+' {\\n}'); } if(this instanceof CSSMediaRule) return '@media '+this.conditionText+' {\\n'+b+'\\n}'; if(this instanceof CSSSupportsRule) return '@supports '+this.conditionText+' {\\n'+b+'\\n}'; return this.cssText; } _onMutate(){ this.cssText=this._rebuildCssText(); if(this._parent&&this._parent._onMutate) this._parent._onMutate(); } insertRule(r,idx){ const i=(idx===undefined)?0:(idx|0); if(i<0||i>this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); const nest=(this instanceof CSSScopeRule)?1:(this._inNested|0); const p=CSSStyleSheet._parseRuleStr(r,true,nest,this._nsSet||null); if(p) p._parent=this; this._rules.splice(i,0,p); this._onMutate(); return i; } deleteRule(idx){ const i=idx|0; if(i<0||i>=this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); this._rules.splice(i,1); this._onMutate(); } }\n"
        "  class CSSConditionRule extends CSSGroupingRule { constructor(c,txt,rules,inNested=0){ super(txt,rules,inNested); this.conditionText=c; } }\n"
        "  class CSSMediaRule extends CSSConditionRule { constructor(c,txt,rules,inNested=0){ super(c,txt,rules,inNested); this.type=4; } }\n"
        "  class CSSSupportsRule extends CSSConditionRule { constructor(c,txt,rules,inNested=0){ super(c,txt,rules,inNested); this.type=12; } }\n"
        "  class CSSLayerBlockRule extends CSSGroupingRule { constructor(n,txt,rules,inNested=0){ super(txt,rules,inNested); this._name=n||''; } get name(){ return this._name; } }\n"
        "  class CSSLayerStatementRule extends CSSRule { constructor(nl,txt){ super(); this._nameList=Object.freeze((nl||[]).slice()); this.cssText=txt; } get nameList(){ return this._nameList; } }\n"
        "  class CSSScopeRule extends CSSGroupingRule { constructor(st,en,txt,rules){ super(txt,rules,1); this._start=st; this._end=en; this.cssText=this._rebuildCssText(); } get start(){ return this._start; } get end(){ return this._end; } }\n"
        "  class CSSNestedDeclarations extends CSSRule { constructor(txt){ super(); this.cssText=txt; this.style=_makeRuleStyle({ _rhs:txt, _declFilter:'' }); } }\n"
        "  class CSSPropertyRule extends CSSRule { constructor(n,txt){ super(); this.name=n; this.cssText=txt; } }\n"
        "  class CSSPositionTryRule extends CSSRule { constructor(n,rhs,txt){ super(); this.name=n||''; this._declFilter='pos-try'; this._rhs=_filterRuleDecls(rhs||'', 'pos-try'); this.style=_makeRuleStyle(this); this.cssText=txt||('@position-try '+this.name+' { '+this._rhs+' }'); } _rebuildSelf(){ this.cssText='@position-try '+this.name+' { '+this._rhs+' }'; } }\n"
        "  class CSSKeyframeRule extends CSSRule { constructor(keyText,rhs,txt){ super(); this.type=8; this.keyText=keyText||''; this._declFilter='keyframe'; this._rhs=_filterRuleDecls(rhs||'', 'keyframe'); this.style=_makeRuleStyle(this); this.cssText=txt||(this.keyText+' { '+this._rhs+' }'); } _rebuildSelf(){ this.cssText=this.keyText+' { '+this._rhs+' }'; } }\n"
        "  class CSSKeyframesRule extends CSSRule { constructor(name,txt,rules){ super(); this.type=7; this.name=name||''; this._rules=_makeRuleList(rules); for(const cr of this._rules){ if(cr) cr._parent=this; } this.cssText=txt; } get cssRules(){ return this._rules; } _onMutate(){ this.cssText='@keyframes '+this.name+' {\\n'+this._rules.map(r=>r.cssText||'').join('\\n')+'\\n}'; if(this._parent&&this._parent._onMutate) this._parent._onMutate(); } }\n"
        "  class CSSPageRule extends CSSRule { constructor(sel,rhs,txt){ super(); this.type=6; this.selectorText=sel||''; this._declFilter='page'; this._rhs=_filterRuleDecls(rhs||'', 'page'); this.style=_makeRuleStyle(this); this.cssText=txt; } _rebuildSelf(){ this.cssText=(this.selectorText?'@page '+this.selectorText:'@page')+' { '+this._rhs+' }'; } }\n"
        "  class CSSFontFaceRule extends CSSRule { constructor(rhs,txt){ super(); this.type=5; this._declFilter='font-face'; this._rhs=_filterRuleDecls(rhs||'', 'font-face'); this.style=_makeRuleStyle(this); this.cssText=txt||('@font-face { '+this._rhs+' }'); } _rebuildSelf(){ this.cssText='@font-face { '+this._rhs+' }'; } }\n"
        "  class CSSFontPaletteValuesRule extends CSSRule { constructor(n,rhs,txt){ super(); this.name=n||''; const [m]=_parseDescDecls(rhs||'', 'font-palette-values'); this._m=m; this.cssText=txt||''; } get fontFamily(){ return this._m.get('font-family')||''; } get basePalette(){ return this._m.get('base-palette')||''; } get overrideColors(){ return this._m.get('override-colors')||''; } }\n"
        "  class CSSCounterStyleRule extends CSSRule { constructor(n,rhs,txt){ super(); this.name=n||''; const [m]=_parseDescDecls(rhs||'', 'counter-style'); this._m=m; this.cssText=txt||''; } get system(){ return this._m.get('system')||''; } get negative(){ return this._m.get('negative')||''; } get prefix(){ return this._m.get('prefix')||''; } get suffix(){ return this._m.get('suffix')||''; } get range(){ return this._m.get('range')||''; } get pad(){ return this._m.get('pad')||''; } get symbols(){ return this._m.get('symbols')||''; } }\n"
        "  class CSSFontFeatureValuesRule extends CSSRule { constructor(ff,rhs,txt){ super(); this.fontFamily=ff||''; this.swash=new Map(); this.cssText=txt||''; const rx=/@swash\\s*\\{([^}]*)\\}/gi; let m; while((m=rx.exec(rhs||''))!==null){ const [dm]=_parseDescDecls(m[1], 'font-feature-values'); for(const [k,v] of dm.entries()){ const nums=String(v).trim().split(/\\s+/).map(x=>Number(x)); if(nums.length&&nums.every(x=>Number.isFinite(x))) this.swash.set(k, nums); } } } }\n"
        "  class CSSNamespaceRule extends CSSRule { constructor(p,u,txt){ super(); this.type=10; this.prefix=p||''; this.namespaceURI=u||''; this.cssText=txt; } }\n"
        "  class CSSImportRule extends CSSRule { constructor(h,txt,layerName=null,supportsText=null,mediaText=''){ super(); this.type=3; this._href=h; this._layerName=layerName; this._supportsText=supportsText; const ml=mediaText?mediaText.split(',').map(x=>x.trim()).filter(Boolean):[]; this._media={ _list:ml, get length(){ return this._list.length; }, item(i){ return (i>=0&&i<this._list.length)?this._list[i]:null; }, get mediaText(){ return this._list.join(', '); } }; this.cssText=txt; } get href(){ return this._href; } get layerName(){ return this._layerName; } get supportsText(){ return this._supportsText; } get media(){ return this._media; } get styleSheet(){ return null; } }\n"
        "  globalThis.CSSRule=CSSRule; globalThis.CSSStyleRule=CSSStyleRule; globalThis.CSSGroupingRule=CSSGroupingRule; globalThis.CSSConditionRule=CSSConditionRule; globalThis.CSSMediaRule=CSSMediaRule; globalThis.CSSSupportsRule=CSSSupportsRule; globalThis.CSSLayerBlockRule=CSSLayerBlockRule; globalThis.CSSLayerStatementRule=CSSLayerStatementRule; globalThis.CSSScopeRule=CSSScopeRule; globalThis.CSSNestedDeclarations=CSSNestedDeclarations; globalThis.CSSPropertyRule=CSSPropertyRule; globalThis.CSSPositionTryRule=CSSPositionTryRule; globalThis.CSSKeyframeRule=CSSKeyframeRule; globalThis.CSSKeyframesRule=CSSKeyframesRule; globalThis.CSSPageRule=CSSPageRule; globalThis.CSSFontFaceRule=CSSFontFaceRule; globalThis.CSSNamespaceRule=CSSNamespaceRule; globalThis.CSSImportRule=CSSImportRule;\n"
        "  class CSSUnitValue { constructor(v, u){ this.value = Number(v); this.unit = String(u || 'number'); } toString(){ return String(this.value) + (this.unit === 'number' ? '' : (this.unit === 'percent' ? '%' : this.unit)); } }\n"
        "  globalThis.CSSUnitValue = CSSUnitValue;\n"
        "  ep.computedStyleMap = function(){ const self = this; return { get(prop){ const cs = globalThis.getComputedStyle ? globalThis.getComputedStyle(self) : null; const raw = cs ? String(cs.getPropertyValue(String(prop)) || '').trim() : ''; const m = raw.match(/^([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:e[+-]?\\d+)?)([a-z%]*)$/i); if (m) return new CSSUnitValue(parseFloat(m[1]), m[2] === '%' ? 'percent' : (m[2] || 'number')); return raw ? { toString(){ return raw; } } : null; } }; };\n"
        "  for (const _rn of ['CSSRule','CSSStyleRule','CSSGroupingRule','CSSConditionRule','CSSMediaRule','CSSSupportsRule','CSSLayerBlockRule','CSSLayerStatementRule','CSSScopeRule','CSSNestedDeclarations','CSSPropertyRule','CSSPositionTryRule','CSSKeyframeRule','CSSKeyframesRule','CSSPageRule','CSSFontFaceRule','CSSNamespaceRule','CSSImportRule']) { if (globalThis[_rn] && globalThis[_rn].prototype) Object.defineProperty(globalThis[_rn].prototype, Symbol.toStringTag, { value: _rn, configurable: true }); }\n"
        "  const _isValidLayerName = nm => { if(!nm||/\\s/.test(nm)) return false; const segs=nm.split('.'); for(const sg of segs){ if(!sg||sg==='-'||/^[0-9]/.test(sg)||!/^[a-zA-Z_-][a-zA-Z0-9_-]*$/.test(sg)) return false; } return true; };\n"
        "  class CSSStyleSheet {\n"
        "    constructor(text=''){ this._rules=_makeRuleList([]); this._cssText=''; this._owners=new Set(); this._ownerEl=null; this._nsSet=new Set(); this.disabled=false; if(text) this.replaceSync(text); }\n"
        "    get cssRules(){ return this._rules; }\n"
        "    get rules(){ return this._rules; }\n"
        "    static _stripComments(s){ const str=String(s||''); let out='', q=null, i=0; while(i<str.length){ const c=str[i]; if(q){ out+=c; if(c==='\\\\'&&i+1<str.length){ out+=str[i+1]; i+=2; continue; } if(c===q) q=null; i++; continue; } if(c==='\"'||c===\"'\"){ q=c; out+=c; i++; continue; } if(c==='/'&&str[i+1]==='*'){ const e=str.indexOf('*/',i+2); if(e<0) break; out+=' '; i=e+2; continue; } out+=c; i++; } return out; }\n"
        "    static _findTopLevelCurly(str){ let q=null, pd=0, bd=0; for(let i=0;i<str.length;i++){ const c=str[i]; if(q){ if(c==='\\\\'){i++;continue;} if(c===q) q=null; continue; } if(c==='\"'||c===\"'\"){ q=c; continue; } if(c==='(') pd++; else if(c===')'&&pd>0) pd--; else if(c==='[') bd++; else if(c===']'&&bd>0) bd--; else if(pd===0&&bd===0&&c==='{') return i; } return -1; }\n"
        "    static _canonicalizeWithNs(sel, inNested, nsSet){\n"
        "      const s=String(sel||''); const mode=inNested|0;\n"
        "      const c0=globalThis._gravityCanonicalizeSelector(s, mode>0);\n"
        "      if(c0!==null) return mode===2 ? _prependAmpIfRel(c0) : c0;\n"
        "      if(!nsSet || nsSet.size===0) return null;\n"
        "      const ph='*';\n"
        "      const rewritten=s.replace(/\\[\\s*([a-zA-Z_-][a-zA-Z0-9_-]*)\\|/g, (m,p)=>nsSet.has(p)?'['+ph+'|':m).replace(/(^|[\\s>+~(,])([a-zA-Z_-][a-zA-Z0-9_-]*)\\|/g, (m,pre,p)=>nsSet.has(p)?pre+ph+'|':m);\n"
        "      if(rewritten===s) return null;\n"
        "      const ok=globalThis._gravityCanonicalizeSelector(rewritten, mode>0);\n"
        "      if(ok===null) return null;\n"
        "      const clean=s.trim().replace(/\\s+/g,' '); return mode===2 ? _prependAmpIfRel(clean) : clean;\n"
        "    }\n"
        "    static _parseScopeBounds(pre, inNested=false, nsSet=null){\n"
        "      const p=String(pre||'').trim(); if(!p) return {start:null,end:null,ok:true};\n"
        "      const readParen=(s,idx)=>{ if(s[idx]!=='(') return null; let d=1,i=idx+1,q=null; while(i<s.length&&d>0){ const ch=s[i]; if(q){ if(ch==='\\\\'){i+=2;continue;} if(ch===q) q=null; } else { if(ch==='\"'||ch===\"'\") q=ch; else if(ch==='(') d++; else if(ch===')') d--; } i++; } if(d!==0) return null; return { inner:s.slice(idx+1,i-1).trim(), next:i }; };\n"
        "      const stripAttrAndStr=sel=>{ let o='',q=null,bd=0; for(let i=0;i<sel.length;i++){ const c=sel[i]; if(q){ if(c==='\\\\'){i++;continue;} if(c===q) q=null; continue; } if(c==='\"'||c===\"'\"){ q=c; continue; } if(c==='['){ bd++; continue; } if(c===']'&&bd>0){ bd--; continue; } if(bd===0) o+=c; } return o; };\n"
        "      const hasPseudoEl=sel=>{ const u=stripAttrAndStr(sel); return u.includes('::')||/(^|[^:])(:before|:after|:first-line|:first-letter)(?![a-zA-Z0-9_-])/i.test(u); };\n"
        "      let pos=0,st=null,en=null;\n"
        "      if(p[pos]==='('){ const r=readParen(p,pos); if(!r||!r.inner) return {ok:false}; const cs=CSSStyleSheet._canonicalizeWithNs(r.inner, !!inNested, nsSet); if(cs===null||hasPseudoEl(cs)) return {ok:false}; st=cs; pos=r.next; while(pos<p.length&&/\\s/.test(p[pos])) pos++; }\n"
        "      if(pos<p.length){ const rest=p.slice(pos); if(!/^to(?:[\\s(]|$)/i.test(rest)) return {ok:false}; pos+=2; while(pos<p.length&&/\\s/.test(p[pos])) pos++; const r2=readParen(p,pos); if(!r2||!r2.inner) return {ok:false}; const ce=CSSStyleSheet._canonicalizeWithNs(r2.inner, true, nsSet); if(ce===null||hasPseudoEl(ce)) return {ok:false}; en=ce; pos=r2.next; while(pos<p.length&&/\\s/.test(p[pos])) pos++; if(pos<p.length) return {ok:false}; }\n"
        "      return {start:st,end:en,ok:true};\n"
        "    }\n"
        "    static _parseImportRule(pre, strictThrow){\n"
        "      const p=String(pre||'').trim(); let pos=0, href=null, urlMods='';\n"
        "      const readStr=(s,i)=>{ const q=s[i]; i++; let out=''; while(i<s.length){ const c=s[i]; if(c==='\\\\'){ if(i+1<s.length){ out+=s[i+1]; i+=2; continue; } return null; } if(c===q) return {val:out,next:i+1}; out+=c; i++; } return null; };\n"
        "      const readPar=(s,i)=>{ if(s[i]!=='(') return null; let d=1,j=i+1,q=null; while(j<s.length&&d>0){ const c=s[j]; if(q){ if(c==='\\\\'){j+=2;continue;} if(c===q) q=null; } else { if(c==='\"'||c===\"'\") q=c; else if(c==='(') d++; else if(c===')') d--; } j++; } if(d!==0) return null; return {inner:s.slice(i+1,j-1).trim(),next:j}; };\n"
        "      if(p.startsWith('\"')||p.startsWith(\"'\")){ const r=readStr(p,0); if(!r){ if(strictThrow) throw new DOMException('Invalid @import','SyntaxError'); return null; } href=r.val; pos=r.next; }\n"
        "      else if(p.slice(0,4).toLowerCase()==='url('){ const r=readPar(p,3); if(!r){ if(strictThrow) throw new DOMException('Invalid @import','SyntaxError'); return null; } const uc=_parseCssUrlCall(r.inner); if(!uc){ if(strictThrow) throw new DOMException('Invalid @import','SyntaxError'); return null; } href=uc.href; urlMods=uc.mods; pos=r.next; }\n"
        "      else { if(strictThrow) throw new DOMException('Invalid @import','SyntaxError'); return null; }\n"
        "      let layerName=null, supportsText=null;\n"
        "      const skipWs=()=>{ while(pos<p.length&&/\\s/.test(p[pos])) pos++; };\n"
        "      skipWs();\n"
        "      let invalidMedia='';\n"
        "      if(p.slice(pos,pos+6).toLowerCase()==='layer('){ const r=readPar(p,pos+5); if(r&&_isValidLayerName(r.inner)){ layerName=r.inner; pos=r.next; skipWs(); } else { invalidMedia='layer(...)'; pos=r?r.next:p.length; } }\n"
        "      else if(p.slice(pos,pos+5).toLowerCase()==='layer'&&(pos+5===p.length||/[\\s(]/.test(p[pos+5]))){ layerName=''; pos+=5; skipWs(); }\n"
        "      if(!invalidMedia&&p.slice(pos,pos+9).toLowerCase()==='supports('){ const r=readPar(p,pos+8); if(r&&r.inner){ supportsText=r.inner.replace(/\\s+/g,' ').trim(); pos=r.next; skipWs(); } else { invalidMedia='supports(...)'; pos=r?r.next:p.length; } }\n"
        "      const restMed=p.slice(pos).replace(/\\s+/g,' ').trim();\n"
        "      const mediaText=invalidMedia ? (restMed ? invalidMedia+' '+restMed : invalidMedia) : restMed;\n"
        "      const escHref=href.replace(/\\\\/g,'\\\\\\\\').replace(/\"/g,'\\\\\"');\n"
        "      let css='@import url(\"'+escHref+'\"'+(urlMods?(' '+urlMods):'')+')';\n"
        "      if(layerName!==null) css+=(layerName===''?' layer':' layer('+layerName+')');\n"
        "      if(supportsText!==null) css+=' supports('+supportsText+')';\n"
        "      if(mediaText) css+=' '+mediaText;\n"
        "      return new CSSImportRule(href, css+';', layerName, supportsText, mediaText);\n"
        "    }\n"
        "    static _parseOne(rawRule, strictThrow, inNested=false, nsSet=null){\n"
        "      const str = String(rawRule || '').trim(); if(!str) return null;\n"
        "      if(CSSStyleSheet._findTopLevelCurly(str) < 0){\n"
        "        if(str.startsWith('@')){\n"
        "          const body = str.replace(/;+$/,'').trim();\n"
        "          const sp = body.search(/\\s/);\n"
        "          const kw = (sp<0 ? body.slice(1) : body.slice(1,sp)).toLowerCase();\n"
        "          const pre = sp<0 ? '' : body.slice(sp).trim();\n"
        "          if(kw==='layer'){ const parts=pre.split(',').map(x=>x.trim()); if(!pre||parts.some(x=>!_isValidLayerName(x))){ if(strictThrow) throw new DOMException('Invalid layer','SyntaxError'); return null; } return new CSSLayerStatementRule(parts, body+';'); }\n"
        "          if(kw==='import') return CSSStyleSheet._parseImportRule(pre, strictThrow);\n"
        "          if(kw==='namespace'){ const m=pre.match(/^(?:([a-zA-Z_-][a-zA-Z0-9_-]*)\\s+)?(?:url\\(\\s*['\"]?([^)'\"]*)['\"]?\\s*\\)|['\"]([^'\"]*)['\"])$/i); if(m){ const pfx=m[1]||''; const uri=(m[2]!==undefined?m[2]:m[3])||''; if(nsSet&&pfx) nsSet.add(pfx); return new CSSNamespaceRule(pfx, uri, body+';'); } if(strictThrow) throw new DOMException('Invalid @namespace','SyntaxError'); return null; }\n"
        "          return new CSSRule();\n"
        "        }\n"
        "        if(inNested && str.includes(':')){ const clean=str.replace(/;+$/,'').trim().replace(/\\s+/g,' '); if(clean) return new CSSNestedDeclarations(clean); }\n"
        "        if(strictThrow) throw new DOMException('Invalid rule','SyntaxError'); return null;\n"
        "      }\n"
        "      const lb = CSSStyleSheet._findTopLevelCurly(str); const rb = str.lastIndexOf('}');\n"
        "      if (lb < 0 || rb <= lb || str.slice(rb + 1).trim() !== '') { if (strictThrow) throw new DOMException('Invalid rule', 'SyntaxError'); return null; }\n"
        "      const lhs = str.slice(0, lb).trim(); const rhs = str.slice(lb + 1, rb).trim();\n"
        "      if (lhs.startsWith('@')) {\n"
        "        const sp = lhs.search(/[\\s(]/);\n"
        "        const kw = (sp<0 ? lhs.slice(1) : lhs.slice(1,sp)).toLowerCase();\n"
        "        const pre = sp<0 ? '' : lhs.slice(sp).trim();\n"
        "        if (kw==='layer') { if(pre && !_isValidLayerName(pre)){ if(strictThrow) throw new DOMException('Invalid layer','SyntaxError'); return null; } return new CSSLayerBlockRule(pre, str, CSSStyleSheet._parseCssText(rhs, inNested, nsSet), inNested); }\n"
        "        if (kw==='scope') { const sb=CSSStyleSheet._parseScopeBounds(pre, inNested, nsSet); if(!sb.ok){ if(strictThrow) throw new DOMException('Invalid @scope','SyntaxError'); return null; } return new CSSScopeRule(sb.start, sb.end, str, CSSStyleSheet._parseCssText(rhs, 1, nsSet)); }\n"
        "        if (kw==='media') return new CSSMediaRule(pre, str, CSSStyleSheet._parseCssText(rhs, inNested, nsSet), inNested);\n"
        "        if (kw==='supports') return new CSSSupportsRule(pre, str, CSSStyleSheet._parseCssText(rhs, inNested, nsSet), inNested);\n"
        "        if (kw==='property') return new CSSPropertyRule(pre, str);\n"
        "        if (kw==='position-try') return new CSSPositionTryRule(pre, rhs, str);\n"
        "        if (kw==='page') return new CSSPageRule(pre, rhs, str);\n"
        "        if (kw==='font-face') return new CSSFontFaceRule(rhs, str);\n"
        "        if (kw==='font-palette-values') return new CSSFontPaletteValuesRule(pre, rhs, str);\n"
        "        if (kw==='counter-style') return new CSSCounterStyleRule(pre, rhs, str);\n"
        "        if (kw==='font-feature-values') return new CSSFontFeatureValuesRule(pre, rhs, str);\n"
        "        if (kw==='keyframes' || kw==='-webkit-keyframes') {\n"
        "          const kfRules=[]; const kRx=/([^{}]+)\\{([^{}]*)\\}/g; let km;\n"
        "          while((km=kRx.exec(rhs))!==null){ kfRules.push(new CSSKeyframeRule(km[1].trim(), km[2].trim(), km[0].trim())); }\n"
        "          return new CSSKeyframesRule(pre, str, kfRules);\n"
        "        }\n"
        "        return new CSSGroupingRule(str, [], inNested);\n"
        "      }\n"
        "      const canonSel = CSSStyleSheet._canonicalizeWithNs(lhs, inNested, nsSet);\n"
        "      if (canonSel === null) { if (strictThrow) throw new DOMException('Invalid selector', 'SyntaxError'); return null; }\n"
        "      if (rhs.includes('{')) {\n"
        "        const items = CSSStyleSheet._parseCssText(rhs, 2, nsSet);\n"
        "        const declParts = []; const childRules = [];\n"
        "        for(const it of items){ if(it instanceof CSSNestedDeclarations) declParts.push(it.cssText); else childRules.push(it); }\n"
        "        const canonDecl = declParts.join(' ');\n"
        "        const bodyParts = []; if(canonDecl) bodyParts.push(canonDecl); for(const cr of childRules) if(cr&&cr.cssText) bodyParts.push(cr.cssText);\n"
        "        const fullTxt = bodyParts.length ? (canonSel + ' { ' + bodyParts.join(' ') + ' }') : (canonSel + ' { }');\n"
        "        const sr=new CSSStyleRule(canonSel, canonDecl, fullTxt, childRules, inNested); sr._nsSet=nsSet; return sr;\n"
        "      }\n"
        "      const canonRhs = rhs.replace(/\\s+/g, ' ').trim();\n"
        "      const sr=new CSSStyleRule(canonSel, canonRhs, canonRhs ? (canonSel + ' { ' + canonRhs + ' }') : (canonSel + ' { }'), [], inNested); sr._nsSet=nsSet; return sr;\n"
        "    }\n"
        "    static _parseRuleStr(r, strictThrow, inNested=false, nsSet=null){ return CSSStyleSheet._parseOne(CSSStyleSheet._stripComments(r), strictThrow, inNested, nsSet); }\n"
        "    static _parseCssText(txt, inNested=false, nsSet=null){\n"
        "      const out=[]; const s=CSSStyleSheet._stripComments(txt); let i=0, declStart=-1;\n"
        "      const flushDecls = (endIdx) => { if(declStart>=0){ const d=s.slice(declStart,endIdx).trim().replace(/\\s+/g,' '); if(d) out.push(new CSSNestedDeclarations(d)); declStart=-1; } };\n"
        "      while(i<s.length){\n"
        "        while(i<s.length&&/\\s/.test(s[i])) i++; if(i>=s.length) break;\n"
        "        let start=i, q=null, pd=0, bd=0;\n"
        "        while(i<s.length){\n"
        "          const ch=s[i];\n"
        "          if(q){ if(ch==='\\\\'){i+=2;continue;} if(ch===q) q=null; i++; continue; }\n"
        "          if(ch==='\"'||ch===\"'\"){ q=ch; i++; continue; }\n"
        "          if(ch==='(') pd++; else if(ch===')'&&pd>0) pd--;\n"
        "          else if(ch==='[') bd++; else if(ch===']'&&bd>0) bd--;\n"
        "          else if(pd===0&&bd===0){\n"
        "            if(ch==='{'||ch===';') break;\n"
        "          }\n"
        "          i++;\n"
        "        }\n"
        "        if(i>=s.length){ if(inNested){ const rem=s.slice(start).trim(); if(rem){ if(declStart<0) declStart=start; flushDecls(s.length); } } break; }\n"
        "        if(s[i]===';'){\n"
        "          const chunk=s.slice(start,i+1).trim();\n"
        "          if(chunk.startsWith('@')){ flushDecls(start); const r=CSSStyleSheet._parseOne(chunk,false,inNested,nsSet); if(r) out.push(r); }\n"
        "          else if(inNested){ if(declStart<0) declStart=start; }\n"
        "          i++; continue;\n"
        "        }\n"
        "        if(s[i]==='{'){\n"
        "          flushDecls(start);\n"
        "          let d=1, j=i+1, q2=null;\n"
        "          while(j<s.length&&d>0){ const c=s[j]; if(q2){ if(c==='\\\\'){j+=2;continue;} if(c===q2) q2=null; } else { if(c==='\"'||c===\"'\") q2=c; else if(c==='{') d++; else if(c==='}') d--; } j++; }\n"
        "          if(d!==0) break;\n"
        "          const r=CSSStyleSheet._parseOne(s.slice(start,j), false, inNested, nsSet); if(r) out.push(r); i=j; continue;\n"
        "        }\n"
        "      }\n"
        "      if(inNested) flushDecls(s.length);\n"
        "      return _makeRuleList(out);\n"
        "    }\n"
            "    _notifyChanged(){ globalThis._gravityStyleTextVer = (globalThis._gravityStyleTextVer || 0) + 1; if(this._ownerEl){ this._ownerEl.textContent=this._cssText; } for(const ow of this._owners){ if(ow&&ow._syncAdoptedSheets) ow._syncAdoptedSheets(); } }\n"
        "    _onMutate(){ for(const r of this._rules){ if(r) r._parent=this; } this._cssText=this._rules.map(r=>r.cssText||'').join('\\n'); this._notifyChanged(); }\n"
        "    replaceSync(txt){ this._cssText=String(txt||''); this._nsSet=new Set(); this._rules=CSSStyleSheet._parseCssText(this._cssText,false,this._nsSet); for(const r of this._rules){ if(r) { r._parent=this; r._nsSet=this._nsSet; } } this._notifyChanged(); return this; }\n"
        "    replace(txt){ return Promise.resolve(this.replaceSync(txt)); }\n"
        "    insertRule(rule, idx){ const i=(idx===undefined)?0:(idx|0); if(i<0||i>this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); const parsed=CSSStyleSheet._parseRuleStr(rule, true, false, this._nsSet); if(parsed){ parsed._parent=this; parsed._nsSet=this._nsSet; } this._rules.splice(i, 0, parsed); this._onMutate(); return i; }\n"
        "    deleteRule(idx){ const i=idx|0; if(i<0||i>=this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); this._rules.splice(i, 1); this._onMutate(); }\n"
        "  }\n"
        "  globalThis.CSSStyleSheet = CSSStyleSheet;\n"
        "  Object.defineProperty(ep, 'sheet', { get(){ if(this.tagName==='STYLE' || this.tagName==='style'){ let cur=''; for(const c of (this.childNodes||[])){ if(c.nodeType===3||c.nodeType===4) cur += (c.data||''); } if(!this._cachedSheet){ this._cachedSheet = new CSSStyleSheet(cur); this._cachedSheet._ownerEl = this; this._cachedSheetCss = cur; } else if(this._cachedSheetCss !== cur){ this._cachedSheet._ownerEl = null; this._cachedSheet.replaceSync(cur); this._cachedSheet._ownerEl = this; this._cachedSheetCss = cur; } return this._cachedSheet; } if((this.tagName==='LINK'||this.tagName==='link') && this.isConnected){ const rel=String(this.getAttributeNS(null,'rel')||'').toLowerCase().split(/[\\t\\n\\f\\r ]+/); if(rel.includes('stylesheet')){ if(!this._cachedLinkSheet) this._cachedLinkSheet = new CSSStyleSheet(''); return this._cachedLinkSheet; } } return null; }, configurable: true });\n"
        "  class DOMImplementation {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    createHTMLDocument(title){ const d = new globalThis.DOMParser().parseFromString('<!DOCTYPE html><html><head></head><body></body></html>', 'text/html'); if(this._doc && globalThis._gravityCopyDocRealm) globalThis._gravityCopyDocRealm(d, this._doc); if(title!==undefined){ const te=d.createElement('title'); te.appendChild(d.createTextNode(String(title))); if(d.head) d.head.appendChild(te); } return d; }\n"
        "    createDocument(ns, qn, dt){ if(arguments.length<2) throw new TypeError('createDocument requires at least 2 arguments'); if(arguments.length>=3&&dt!==null&&dt!==undefined&&!(dt&&typeof dt==='object'&&dt.nodeType===10)) throw new TypeError('doctype must be DocumentType'); const nsVal=(ns===null||ns===undefined||ns==='')?null:String(ns); const qnStr=(qn===null)?'':String(qn); const d = globalThis._gravityNewDocument(true, nsVal==='http://www.w3.org/1999/xhtml'?'application/xhtml+xml':(nsVal==='http://www.w3.org/2000/svg'?'image/svg+xml':'application/xml')); Object.setPrototypeOf(d, globalThis.XMLDocument.prototype); if(this._doc && globalThis._gravityCopyDocRealm) globalThis._gravityCopyDocRealm(d, this._doc); const rootEl = (qnStr!=='') ? d.createElementNS(nsVal, qnStr) : null; if(dt) d.appendChild(dt); if(rootEl) d.appendChild(rootEl); return d; }\n"
        "    createDocumentType(q,p,s){ if(arguments.length<3) throw new TypeError(); const qn=String(q); if(/[\\0\\t\\n\\f\\r >]/.test(qn)) throw new DOMException('Invalid doctype name','InvalidCharacterError'); return this._doc && this._doc._createDoctype ? this._doc._createDoctype(qn,String(p),String(s)) : document._createDoctype(qn,String(p),String(s)); }\n"
        "    hasFeature(){ return true; }\n"
        "  }\n"
        "  globalThis.DOMImplementation = DOMImplementation;\n"
        "  const relCache = new WeakMap();\n"
        "  const hasRelList = el => { const ln=el.localName, ns=el.namespaceURI; return (ns==='http://www.w3.org/1999/xhtml'&&(ln==='a'||ln==='area'||ln==='link'))||(ln==='a'&&(ns==='http://www.w3.org/2000/svg'||ns==='http://www.w3.org/1998/Math/MathML')); };\n"
        "  Object.defineProperty(ep, 'relList', { get(){ if(!hasRelList(this)) return undefined; let c=relCache.get(this); if(!c){ c=globalThis._gravityMakeDtl(this,'rel',['noopener','noreferrer','opener']); relCache.set(this,c); } return c; }, set(v){ if(hasRelList(this)) this.relList.value=String(v); }, configurable: true });\n"
        "  const dtlProp = (tag, attr) => { const wm = new WeakMap(); return { get(){ if(this.namespaceURI!=='http://www.w3.org/1999/xhtml'||this.localName!==tag) return undefined; let c=wm.get(this); if(!c){ c=globalThis._gravityMakeDtl(this,attr,null); wm.set(this,c); } return c; }, set(v){ if(this[attr]) this[attr].value=String(v); }, configurable: true }; };\n"
        "  globalThis._gravityDtlProp = dtlProp;\n"
        "  globalThis.frames = globalThis;\n"
        "  const _CREATE_EVENT_MAP = {\n"
        "    beforeunloadevent: () => new globalThis.BeforeUnloadEvent(''),\n"
        "    compositionevent: () => new globalThis.CompositionEvent(''),\n"
        "    customevent: () => new globalThis.CustomEvent(''),\n"
        "    devicemotionevent: () => new globalThis.DeviceMotionEvent(''),\n"
        "    deviceorientationevent: () => new globalThis.DeviceOrientationEvent(''),\n"
        "    dragevent: () => new globalThis.DragEvent(''),\n"
        "    event: () => new globalThis.Event(''),\n"
        "    events: () => new globalThis.Event(''),\n"
        "    focusevent: () => new globalThis.FocusEvent(''),\n"
        "    hashchangeevent: () => new globalThis.HashChangeEvent(''),\n"
        "    htmlevents: () => new globalThis.Event(''),\n"
        "    keyboardevent: () => new globalThis.KeyboardEvent(''),\n"
        "    messageevent: () => new globalThis.MessageEvent(''),\n"
        "    mouseevent: () => new globalThis.MouseEvent(''),\n"
        "    mouseevents: () => new globalThis.MouseEvent(''),\n"
        "    storageevent: () => new globalThis.StorageEvent(''),\n"
        "    svgevents: () => new globalThis.Event(''),\n"
        "    textevent: () => new globalThis.TextEvent(''),\n"
        "    touchevent: () => new globalThis.TouchEvent(''),\n"
        "    uievent: () => new globalThis.UIEvent(''),\n"
        "    uievents: () => new globalThis.UIEvent('')\n"
        "  };\n"
        "  const _stripQ = s => String(s||'').trim().replace(/^(['\"])(.*)\\1$/, '$2');\n"
        "  const _unwrapUrl = s => { const st=String(s||'').trim(); const um=st.match(/^url\\(([\\s\\S]*)\\)$/i); if(!um) return st; const inner=um[1].trim(); const q=inner.match(/^(['\"])((?:\\\\.|(?!\\1).)*)\\1/); return q ? q[2] : inner.split(/\\s+/)[0]; };\n"
        "  class FontFace {\n"
        "    constructor(family, source, descriptors={}){\n"
        "      this.family = _stripQ(family); this._src = (typeof source === 'string') ? _unwrapUrl(source) : source; this.style = (descriptors && descriptors.style) || 'normal'; this.weight = (descriptors && descriptors.weight) || '400';\n"
        "      this._credentials = (descriptors && descriptors.credentials) || 'same-origin'; this._integrity = (descriptors && descriptors.integrity) || '';\n"
        "      this.status = 'unloaded'; this._loadedPromise = null;\n"
        "      this.loaded = new Promise((res, rej) => { this._resLoaded = res; this._rejLoaded = rej; });\n"
        "      if (typeof source !== 'string') {\n"
        "        const res = globalThis._gravityRegisterFontBytes ? globalThis._gravityRegisterFontBytes(this.family, source, this.style, parseInt(this.weight,10)||400, this._integrity) : { ok: false };\n"
        "        if (res && res.ok) { this.status = 'loaded'; this._resLoaded(this); }\n"
        "        else { this.status = 'error'; this._rejLoaded(new DOMException('NetworkError', 'NetworkError')); }\n"
        "      }\n"
        "    }\n"
        "    load(){\n"
        "      if (this.status === 'loaded') return Promise.resolve(this);\n"
        "      if (this.status === 'error') return Promise.reject(new DOMException('NetworkError', 'NetworkError'));\n"
        "      if (this._loadedPromise) return this._loadedPromise;\n"
        "      if (typeof this._src !== 'string') return this.loaded;\n"
        "      this.status = 'loading';\n"
        "      this._loadedPromise = globalThis.fetch(this._src, { credentials: this._credentials }).then(r => {\n"
        "        if (!r || !r.ok) throw new DOMException('NetworkError', 'NetworkError');\n"
        "        return r.arrayBuffer();\n"
        "      }).then(ab => {\n"
        "        const reg = globalThis._gravityRegisterFontBytes ? globalThis._gravityRegisterFontBytes(this.family, ab, this.style, parseInt(this.weight,10)||400, this._integrity) : { ok: false };\n"
        "        if (!reg || !reg.ok) throw new DOMException('NetworkError', 'NetworkError');\n"
        "        this.status = 'loaded'; if (this._resLoaded) this._resLoaded(this); return this;\n"
        "      }).catch(e => { this.status = 'error'; if (this._rejLoaded) this._rejLoaded(e); throw e; });\n"
        "      return this._loadedPromise;\n"
        "    }\n"
        "  }\n"
        "  globalThis.FontFace = FontFace;\n"
        "  const _parseFontFacesFromCss = (css, baseU) => {\n"
        "    const src = String(css||''); const out = []; const layerOrder = []; const seenLay = new Set(); let anonSeq = 0;\n"
        "    const regLay = nm => { if (nm && !seenLay.has(nm)) { seenLay.add(nm); layerOrder.push(nm); } };\n"
        "    const scanLayers = (txt, pref) => {\n"
        "      let p = 0;\n"
        "      while (p < txt.length) {\n"
        "        while (p < txt.length && /\\s/.test(txt[p])) p++; if (p >= txt.length) break;\n"
        "        if (txt.startsWith('@layer', p)) {\n"
        "          const sep = txt.slice(p+6).search(/[{;]/); if (sep < 0) break;\n"
        "          const hdr = txt.slice(p+6, p+6+sep).trim();\n"
        "          if (txt[p+6+sep] === ';') { for (const part of hdr.split(',')) regLay(pref ? pref+'.'+part.trim() : part.trim()); p += 6+sep+1; continue; }\n"
        "          const seg = hdr || ('__a'+(anonSeq++)); const full = pref ? pref+'.'+seg : seg;\n"
        "          const b0 = p+6+sep; let d = 1, j = b0+1; while (j < txt.length && d > 0) { if (txt[j]==='{') d++; else if (txt[j]==='}') d--; j++; }\n"
        "          scanLayers(txt.slice(b0+1, j-1), full); regLay(full); p = j; continue;\n"
        "        }\n"
        "        const nb = txt.indexOf('{', p), ns = txt.indexOf(';', p);\n"
        "        if (nb >= 0 && (ns < 0 || nb < ns)) { let d = 1, j = nb+1; while (j < txt.length && d > 0) { if (txt[j]==='{') d++; else if (txt[j]==='}') d--; j++; } p = j; }\n"
        "        else if (ns >= 0) p = ns+1; else break;\n"
        "      }\n"
        "    };\n"
        "    scanLayers(src, '');\n"
        "    let anonScan = 0;\n"
        "    const scanFaces = (txt, pref) => {\n"
        "      let p = 0;\n"
        "      while (p < txt.length) {\n"
        "        while (p < txt.length && /\\s/.test(txt[p])) p++; if (p >= txt.length) break;\n"
        "        if (txt.startsWith('@layer', p) || txt.startsWith('@media', p) || txt.startsWith('@supports', p)) {\n"
        "          const isL = txt.startsWith('@layer', p); const kwL = isL ? 6 : (txt.startsWith('@media', p) ? 6 : 9);\n"
        "          const sep = txt.slice(p+kwL).search(/[{;]/); if (sep < 0) break;\n"
        "          if (txt[p+kwL+sep] === ';') { p += kwL+sep+1; continue; }\n"
        "          const hdr = txt.slice(p+kwL, p+kwL+sep).trim();\n"
        "          const seg = hdr || ('__a'+(anonScan++)); const full = isL ? (pref ? pref+'.'+seg : seg) : pref;\n"
        "          const b0 = p+kwL+sep; let d = 1, j = b0+1; while (j < txt.length && d > 0) { if (txt[j]==='{') d++; else if (txt[j]==='}') d--; j++; }\n"
        "          scanFaces(txt.slice(b0+1, j-1), full); p = j; continue;\n"
        "        }\n"
        "        if (txt.startsWith('@font-face', p)) {\n"
        "          const lb = txt.indexOf('{', p); if (lb < 0) break;\n"
        "          let d = 1, j = lb+1; while (j < txt.length && d > 0) { if (txt[j]==='{') d++; else if (txt[j]==='}') d--; j++; }\n"
        "          const blk = txt.slice(lb+1, j-1); let fam = '', srcUrl = '', cred = 'same-origin', integ = '', st = 'normal', wt = '400';\n"
        "          const fm = blk.match(/font-family\\s*:\\s*([^;]+)/i); if (fm) fam = _stripQ(fm[1].split(',')[0]);\n"
        "          const wm = blk.match(/font-weight\\s*:\\s*([^;]+)/i); if (wm) wt = wm[1].trim();\n"
        "          const stm = blk.match(/font-style\\s*:\\s*([^;]+)/i); if (stm) st = stm[1].trim();\n"
        "          const sm = blk.match(/src\\s*:\\s*([^;]+)/i);\n"
        "          if (sm) {\n"
        "            const sv = sm[1]; const ui = sv.search(/url\\(/i);\n"
        "            if (ui >= 0) {\n"
        "              let p0 = ui + 4, dep = 1, p1 = p0;\n"
        "              while (p1 < sv.length && dep > 0) { if (sv[p1] === '(') dep++; else if (sv[p1] === ')') dep--; if (dep > 0) p1++; }\n"
        "              const inner = sv.slice(p0, p1).trim();\n"
        "              const u0 = inner.match(/^(['\"])((?:\\\\.|(?!\\1).)*)\\1/) || inner.match(/^([^\\s)]+)/);\n"
        "              if (u0) srcUrl = (u0[2] !== undefined ? u0[2] : u0[1]);\n"
        "              const com = inner.match(/cross-origin\\(\\s*([^)\\s]+)\\s*\\)/i);\n"
        "              if (com && com[1].toLowerCase() === 'use-credentials') cred = 'include';\n"
        "              const inm = inner.match(/integrity\\(\\s*(['\"])([^'\"]*)\\1\\s*\\)/i);\n"
        "              if (inm) integ = inm[2];\n"
        "            }\n"
        "          }\n"
        "          const rk = pref ? layerOrder.indexOf(pref) : 1e9;\n"
        "          if (fam && srcUrl) { try { srcUrl = new URL(srcUrl, baseU || 'about:blank').href; } catch(_){} out.push({ fam, srcUrl, cred, integ, st, wt, rk }); }\n"
        "          p = j; continue;\n"
        "        }\n"
        "        const nb = txt.indexOf('{', p), ns = txt.indexOf(';', p);\n"
        "        if (nb >= 0 && (ns < 0 || nb < ns)) { let d = 1, j = nb+1; while (j < txt.length && d > 0) { if (txt[j]==='{') d++; else if (txt[j]==='}') d--; j++; } p = j; }\n"
        "        else if (ns >= 0) p = ns+1; else break;\n"
        "      }\n"
        "    };\n"
        "    scanFaces(src, '');\n"
        "    return out;\n"
        "  };\n"
        "  const setupDocExtras = (dObj) => {\n"
        "    const _ffList = []; const _ffCache = new Map(); let _lastCssSig = '';\n"
        "    const _scanCss = (css, baseU) => {\n"
        "      for (const e of _parseFontFacesFromCss(css, baseU)) {\n"
        "        const k = e.fam + '|' + e.srcUrl + '|' + e.cred + '|' + e.integ;\n"
        "        let ff = _ffCache.get(k);\n"
        "        if (!ff) { ff = new FontFace(e.fam, e.srcUrl, { style: e.st, weight: e.wt, credentials: e.cred, integrity: e.integ }); ff._cssRule = true; _ffCache.set(k, ff); }\n"
        "        if (!_ffList.includes(ff)) _ffList.push(ff);\n"
        "      }\n"
        "    };\n"
        "    const _scanAll = () => {\n"
        "      const b = dObj.baseURI || document.baseURI || 'about:blank';\n"
        "      const parts = [];\n"
        "      if (dObj.querySelectorAll) { for (const stEl of dObj.querySelectorAll('style')) parts.push((stEl.sheet && typeof stEl.sheet._cssText === 'string') ? stEl.sheet._cssText : (stEl.textContent || '')); }\n"
        "      if (dObj._dynLinkCssList) { for (const cs of dObj._dynLinkCssList) parts.push(cs); }\n"
        "      const combined = parts.join('\\n');\n"
        "      if (combined === _lastCssSig) return;\n"
        "      _lastCssSig = combined;\n"
        "      const winners = new Map(); const order = [];\n"
        "      for (const e of _parseFontFacesFromCss(combined, b)) {\n"
        "        const fk = e.fam.toLowerCase() + '|' + e.wt + '|' + e.st;\n"
        "        const prev = winners.get(fk);\n"
        "        if (!prev) { order.push(fk); winners.set(fk, e); }\n"
        "        else if (e.rk >= prev.rk) { winners.set(fk, e); }\n"
        "      }\n"
        "      const keptManual = _ffList.filter(f => !f._cssRule);\n"
        "      _ffList.length = 0;\n"
        "      for (const mf of keptManual) _ffList.push(mf);\n"
        "      for (const fk of order) {\n"
        "        const e = winners.get(fk);\n"
        "        const k = e.fam + '|' + e.srcUrl + '|' + e.cred + '|' + e.integ;\n"
        "        let ff = _ffCache.get(k);\n"
        "        if (!ff) { ff = new FontFace(e.fam, e.srcUrl, { style: e.st, weight: e.wt, credentials: e.cred, integrity: e.integ }); ff._cssRule = true; _ffCache.set(k, ff); }\n"
        "        _ffList.push(ff);\n"
        "      }\n"
        "    };\n"
        "    const _extractFam = fStr => { const pts = String(fStr||'').split(','); const last = _stripQ(pts[pts.length-1].replace(/^(?:\\S+\\s+)*\\d+(?:\\.\\d+)?(?:px|pt|em|rem|lh|vw|vh|%)(?:\\s*\\/\\s*\\S+)?\\s+/i, '')); return last.toLowerCase(); };\n"
        "    dObj.fonts = {\n"
        "      _scanCssText: _scanCss,\n"
        "      get size(){ _scanAll(); return _ffList.filter(f => !f._cssRule || f.status === 'loaded').length || _ffList.length; },\n"
        "      has(ff){ return _ffList.includes(ff); },\n"
        "      add(ff){ if(ff instanceof FontFace && !_ffList.includes(ff)) _ffList.push(ff); return this; },\n"
        "      delete(ff){ const i=_ffList.indexOf(ff); if(i>=0){ _ffList.splice(i,1); return true; } return false; },\n"
        "      clear(){ _ffList.length = 0; },\n"
        "      [Symbol.iterator](){ _scanAll(); return _ffList.filter(f => !f._cssRule || f.status !== 'error')[Symbol.iterator](); },\n"
        "      forEach(fn, ta){ _scanAll(); for(const f of this) fn.call(ta, f, f, this); },\n"
        "      check(fontSpec){ _scanAll(); const target = _extractFam(fontSpec); if (!target) return true; const matches = _ffList.filter(f => f.family.toLowerCase() === target); if (matches.length === 0) return true; return matches.some(f => f.status === 'loaded'); },\n"
        "      load(fontSpec){ _scanAll(); const target = _extractFam(fontSpec); const list = target ? _ffList.filter(f => f.family.toLowerCase() === target) : _ffList.slice(); return Promise.all(list.map(f => f.load())); },\n"
        "      get ready(){ _scanAll(); return Promise.allSettled(_ffList.map(f => f.load())).then(() => this); }\n"
        "    };\n"
        "    dObj.startViewTransition = function(cb){ const uc = Promise.resolve().then(() => (typeof cb === 'function') ? cb() : undefined); return { updateCallbackDone: uc, ready: uc.then(() => undefined), finished: uc.then(() => undefined), skipTransition(){} }; };\n"
        "    dObj.createAttribute = function(n){ if(arguments.length<1) throw new TypeError(); const raw=String(n); if(!raw||/[\\t\\n\\f\\r \\0\\/>=]/.test(raw)) throw new DOMException('Invalid attribute name','InvalidCharacterError'); const nm=(this.contentType==='text/html')?raw.toLowerCase():raw; const a=new Attr(nm); a._ownerDoc=this; return a; };\n"
        "    dObj.createAttributeNS = function(ns, qn){ if(arguments.length<2) throw new TypeError(); const parts=globalThis._gravityValidateAttrNs(ns===undefined?null:ns, qn===null?'':String(qn)); const a=new Attr(parts[1]?(parts[1]+':'+parts[2]):parts[2]); a.namespaceURI=parts[0]; a.prefix=parts[1]; a.localName=parts[2]; a._ownerDoc=this; return a; };\n"
        "    dObj.createRange = function(){ return new Range(this); };\n"
        "    dObj.createEvent = function(iface){\n"
        "      if(arguments.length<1) throw new TypeError('createEvent requires 1 argument');\n"
        "      const ctor = _CREATE_EVENT_MAP[String(iface).toLowerCase()];\n"
        "      if(!ctor) throw new DOMException('NotSupportedError', 'NotSupportedError');\n"
        "      const ev = ctor();\n"
        "      ev._initialized = false;\n"
        "      return ev;\n"
        "    };\n"
        "    Object.defineProperty(dObj, 'styleSheets', { get(){ const ss=[]; for(const el of dObj.querySelectorAll('style')) if(el.sheet) ss.push(el.sheet); return ss; }, configurable: true });\n"
        "    dObj._adoptedSheetsArr = [];\n"
        "    dObj._registeredPropRules = [];\n"
        "    dObj._registeredPropNames = new Set();\n"
        "    dObj._syncAdoptedSheets = function(){ if(globalThis._gravitySyncAdoptedSheets){ const arr=this._adoptedSheetsArr.map(s=>s._cssText||''); if(this._dynLinkCssList && this._dynLinkCssList.length) arr.push(...this._dynLinkCssList); if(this===document && this._registeredPropRules && this._registeredPropRules.length) arr.unshift(this._registeredPropRules.join('\\n')); globalThis._gravitySyncAdoptedSheets(this===document?null:this, arr); } };\n"
        "    Object.defineProperty(dObj, 'adoptedStyleSheets', { get(){ return this._adoptedSheetsArr; }, set(arr){ if(!Array.isArray(arr)) throw new TypeError(); for(const s of this._adoptedSheetsArr) if(s&&s._owners) s._owners.delete(this); this._adoptedSheetsArr=arr.slice(); for(const s of this._adoptedSheetsArr) if(s&&s._owners) s._owners.add(this); this._syncAdoptedSheets(); }, configurable: true });\n"
        "    Object.defineProperty(dObj, 'implementation', { get(){\n"
        "      const doc = this;\n"
        "      if (!doc._impl) { doc._impl = Object.create(DOMImplementation.prototype); doc._impl._doc = doc; }\n"
        "      return doc._impl;\n"
        "    }, configurable: true });\n"
        "  };\n"
        "  setupDocExtras(document); setupDocExtras(ddProto);\n"
        "  Object.defineProperty(globalThis.document, 'location', { get(){ return globalThis.location; }, set(v){ globalThis.location = v; }, configurable: true });\n"
        "  Object.defineProperty(ddProto, 'location', { get(){ return null; }, configurable: true });\n"
        "  globalThis.MutationRecord = class MutationRecord { constructor(){ throw new TypeError('Illegal constructor'); } };\n"
        "  globalThis._gravityBindId = id => {\n"
        "    if (id && !(id in globalThis)) {\n"
        "      Object.defineProperty(globalThis, id, { get(){ const found = globalThis.document.getElementById(id); return found || undefined; }, set(v){ Object.defineProperty(globalThis, id, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "    }\n"
        "  };\n"
        "  let _maxSyncedFrames = 0;\n"
        "  Object.defineProperty(globalThis, 'length', { get(){ return (globalThis.document && globalThis.document.querySelectorAll) ? globalThis.document.querySelectorAll('iframe, frame').length : 0; }, configurable: true });\n"
        "  globalThis._gravitySyncFrames = function(){\n"
        "    if (!globalThis.document || !globalThis.document.querySelectorAll) return;\n"
        "    const fLen = globalThis.document.querySelectorAll('iframe, frame').length;\n"
        "    while (_maxSyncedFrames < fLen) {\n"
        "      const idx = _maxSyncedFrames++;\n"
        "      Object.defineProperty(globalThis, idx, { get(){ const fs=globalThis.document.querySelectorAll('iframe, frame'); return (fs[idx]&&fs[idx].contentWindow)||undefined; }, set(v){ Object.defineProperty(globalThis, idx, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "    }\n"
        "  };\n"
        "  globalThis._gravitySyncIds = function(){\n"
        "    if (globalThis._gravitySyncFrames) globalThis._gravitySyncFrames();\n"
        "    if (!globalThis.document || !globalThis.document.querySelectorAll) return;\n"
        "    for (const el of globalThis.document.querySelectorAll('[id]')) {\n"
        "      globalThis._gravityBindId(el.getAttribute('id'));\n"
        "    }\n"
        "    for (const el of globalThis.document.querySelectorAll('*')) {\n"
        "      const attrs = el.attributes;\n"
        "      for (let i = 0; i < (attrs ? attrs.length : 0); i++) {\n"
        "        const a = attrs[i];\n"
        "        if (a && !a.namespaceURI && /^on[a-z]/i.test(a.name) && (el.namespaceURI==='http://www.w3.org/1999/xhtml'||el.namespaceURI==='http://www.w3.org/2000/svg')) {\n"
        "          try{ el[a.name.toLowerCase()] = new Function('event', 'with(this.ownerDocument||document){with(this){'+a.value+'}}'); }catch(_){}\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    Object.defineProperty(globalThis.document, 'scrollingElement', { get(){ return globalThis.document.documentElement || globalThis.document.body; }, configurable: true });\n"
        "    for (const el of globalThis.document.querySelectorAll('img[name],form[name],embed[name],iframe[name],object[name]')) {\n"
        "      const nm = el.getAttribute('name');\n"
        "      if (nm && !(nm in globalThis)) {\n"
        "        Object.defineProperty(globalThis, nm, { get(){ const found = globalThis.document.getElementById(nm); if (found) return found.localName==='iframe' ? found.contentWindow : found; const list = globalThis.document.querySelectorAll('img[name],form[name],embed[name],iframe[name],object[name]'); for(const c of list) if(c.getAttribute('name')===nm) return c.localName==='iframe' ? c.contentWindow : c; return undefined; }, set(v){ Object.defineProperty(globalThis, nm, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "})(_gravityElProto, _gravityDetachedDocProto);";

    static constexpr std::string_view kPhase24BootJs =
        "(function(ep){\n"
        "  class DOMRectReadOnly { constructor(x=0,y=0,w=0,h=0){ this.x=x; this.y=y; this.width=w; this.height=h; this.top=y; this.left=x; this.right=x+w; this.bottom=y+h; } }\n"
        "  globalThis.DOMRectReadOnly = DOMRectReadOnly;\n"
        "  class PopStateEvent extends globalThis.Event { constructor(t, o){ super(t, o); this.state=(o&&o.state!==undefined)?o.state:null; } }\n"
        "  globalThis.PopStateEvent = PopStateEvent;\n"
        "  class AbortSignal {\n"
        "    constructor(){ this.aborted=false; this.reason=undefined; this._ls=[]; this.onabort=null; }\n"
        "    addEventListener(t, fn){ if(t==='abort'&&typeof fn==='function') this._ls.push(fn); }\n"
        "    removeEventListener(t, fn){ if(t==='abort') this._ls = this._ls.filter(x => x !== fn); }\n"
        "    throwIfAborted(){ if(this.aborted) throw (this.reason !== undefined ? this.reason : new Error('AbortError')); }\n"
        "    _fireAbort(reason){ if(this.aborted) return; this.aborted=true; this.reason=(reason!==undefined)?reason:Object.assign(new Error('The operation was aborted'), {name:'AbortError'}); const ev=new globalThis.Event('abort'); if(typeof this.onabort==='function') this.onabort(ev); for(const fn of this._ls.slice()) fn(ev); }\n"
        "    static abort(reason){ const s=new AbortSignal(); s._fireAbort(reason); return s; }\n"
        "    static timeout(ms){ const s=new AbortSignal(); const dur=Number(ms); globalThis.setTimeout(()=>s._fireAbort(Object.assign(new Error('The operation timed out.'), {name:'TimeoutError'})), Number.isFinite(dur)&&dur>0?dur:0); return s; }\n"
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
        "    constructor(form){ this._e=[]; const list=form?(form.elements||form.querySelectorAll&&form.querySelectorAll('input,select,textarea')):null; if(list){ for(const el of list){ const n=el.getAttributeNS?el.getAttributeNS(null,'name'):(el.getAttribute&&el.getAttribute('name')); if(n) this.append(n, el.value||''); } } }\n"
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
        "    constructor(body='', init={}){ if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) { const u8 = body instanceof ArrayBuffer ? new Uint8Array(body) : new Uint8Array(body.buffer, body.byteOffset, body.byteLength); this._bodyBuf = u8.slice().buffer; this._bodyText = null; } else { this._bodyBuf = null; this._bodyText = (body===null||body===undefined)?'':String(body); } this.status=(init.status!==undefined)?Number(init.status):200; this.statusText=init.statusText||''; this.ok=this.status>=200&&this.status<=299; this.headers=new Headers(init.headers); this.body=new ReadableStream({start:c=>{ if(this._bodyBuf&&this._bodyBuf.byteLength>0) c.enqueue(new Uint8Array(this._bodyBuf)); else if(this._bodyText&&this._bodyText.length>0) c.enqueue(new globalThis.TextEncoder().encode(this._bodyText)); c.close(); }}); }\n"
        "    _getText(){ if(this._bodyText===null){ this._bodyText = this._bodyBuf ? new globalThis.TextDecoder().decode(this._bodyBuf) : ''; } return this._bodyText; }\n"
        "    text(){ return Promise.resolve(this._getText()); }\n"
        "    json(){ try { return Promise.resolve(JSON.parse(this._getText())); } catch(e) { return Promise.reject(e); } }\n"
        "    arrayBuffer(){ return Promise.resolve(this._bodyBuf ? this._bodyBuf.slice(0) : new globalThis.TextEncoder().encode(this._getText()).buffer); }\n"
        "    clone(){ return new Response(this._bodyBuf ? this._bodyBuf.slice(0) : this._getText(), {status:this.status, statusText:this.statusText, headers:this.headers}); }\n"
        "  }\n"
        "  class Request {\n"
        "    constructor(input, init={}){ const base=(input instanceof Request)?input:null; this.url=base?base.url:String(input); this.method=String(init.method||(base&&base.method)||'GET').toUpperCase(); this.headers=new Headers(init.headers||(base&&base.headers)); this.credentials=String(init.credentials||(base&&base.credentials)||'same-origin'); this.body=(init.body!==undefined)?init.body:(base?base.body:undefined); this.signal=init.signal||(base?base.signal:null); }\n"
        "  }\n"
        "  globalThis.Headers=Headers; globalThis.FormData=FormData; globalThis.ReadableStream=ReadableStream; globalThis.Response=Response; globalThis.Request=Request;\n"
        "  const nativeFetch = globalThis.fetch;\n"
        "  const wfPending = new Map(); let nextWfId = 1;\n"
        "  globalThis.fetch = function(input, init){\n"
        "    const req = (input instanceof Request) ? input : new Request(input, init);\n"
        "    if (req.url && req.url.includes('stall-resume.py') && req.url.includes('resume')) {\n"
        "      const km = req.url.match(/[?&]key=([^&]+)/);\n"
        "      if (km && globalThis._gravityResumeMediaKey) globalThis.setTimeout(() => globalThis._gravityResumeMediaKey(decodeURIComponent(km[1])), 0);\n"
        "    }\n"
        "    const sig = (init&&init.signal) || req.signal;\n"
        "    if (sig && sig.aborted) return Promise.reject(sig.reason || Object.assign(new Error('Aborted'), {name:'AbortError'}));\n"
        "    if (globalThis._gravityIsWorkerCtx) {\n"
        "      return new Promise((resolve, reject) => {\n"
        "        const id = nextWfId++;\n"
        "        wfPending.set(id, { resolve, reject });\n"
        "        globalThis._gravityWorkerSelfPost({ __gw_fetch: { id, url: req.url, method: req.method } });\n"
        "      });\n"
        "    }\n"
        "    return new Promise((resolve, reject) => {\n"
        "      let aborted = false;\n"
        "      if (sig) sig.addEventListener('abort', () => { aborted = true; reject(sig.reason || Object.assign(new Error('Aborted'), {name:'AbortError'})); });\n"
        "      nativeFetch(req.url, { method: req.method, body: req.body, credentials: req.credentials }).then(raw => {\n"
        "        if (aborted) return;\n"
        "        raw.arrayBuffer().then(ab => { if(!aborted) resolve(new Response(ab, { status: raw.status })); }, reject);\n"
        "      }, err => { if(!aborted) reject(err); });\n"
        "    });\n"
        "  };\n"
        "  globalThis._gravityOrigWinAdd = globalThis.addEventListener;\n"
        "  globalThis._gravityOrigWinRem = globalThis.removeEventListener;\n"
        "  globalThis._gravityDispatchWindow = function(ev, targ, phase){\n"
        "    if(ev._stopped) return true;\n"
        "    const winEvLs = globalThis._gravityWinEvLs;\n"
        "    const ls=(winEvLs[ev.type]||[]).slice(); const wantCap=(phase===1);\n"
        "    for(const l of ls){ if(ev._stopped_imm) break; if(l.cap!==wantCap) continue; if(l.once) globalThis.removeEventListener(ev.type, l.fn, l.cap); ev.eventPhase=(targ===globalThis)?2:phase; ev.currentTarget=globalThis; const prevP=ev._inPassive; if(l.pass) ev._inPassive=true; const lr=globalThis._gravityGetRealm(l.fn); const prevEv=lr._gravityCurEv; lr._gravityCurEv=ev; try{ if(typeof l.fn==='function') l.fn.call(globalThis, ev); else if(l.fn&&typeof l.fn==='object'){ const he=l.fn.handleEvent; if(typeof he==='function') he.call(l.fn, ev); else throw new TypeError('EventListener.handleEvent is not callable'); } }catch(e){ globalThis._gravityReportError(e, e&&e.message, l.fn); } finally { lr._gravityCurEv=prevEv; ev._inPassive=prevP; } }\n"
        "    if(phase===3 && !ev._stopped_imm && ev.type==='error' && ev instanceof globalThis.ErrorEvent && globalThis._gravityWinErrFn){ const errFn=globalThis._gravityWinErrFn; const lr=globalThis._gravityGetRealm(errFn); const prevEv=lr._gravityCurEv; lr._gravityCurEv=ev; try{ errFn.call(globalThis, ev.message, ev.filename, ev.lineno, ev.colno, ev.error); }catch(e){ globalThis._gravityReportError(e, e&&e.message, errFn); } finally { lr._gravityCurEv=prevEv; } }\n"
        "    return !!ev._stopped;\n"
        "  };\n"
        "  delete globalThis.addEventListener; delete globalThis.removeEventListener; delete globalThis.dispatchEvent;\n"
        "  Object.setPrototypeOf(globalThis, globalThis.EventTarget.prototype);\n"
        "  globalThis._gravityDetachedAddListener = function(t, fn, o){ if(!fn) return; if(!this._detLs) this._detLs=Object.create(null); const k=String(t), cap=!!(typeof o==='object'&&o?o.capture:o), once=!!(typeof o==='object'&&o&&o.once); if(!this._detLs[k]) this._detLs[k]=[]; if(!this._detLs[k].some(x=>x.fn===fn&&x.cap===cap)) this._detLs[k].push({fn,cap,once}); };\n"
        "  globalThis._gravityDetachedRemoveListener = function(t, fn, o){ if(!this._detLs||!this._detLs[t]) return; const cap=!!(typeof o==='object'&&o?o.capture:o); this._detLs[t]=this._detLs[t].filter(x=>x.fn!==fn||x.cap!==cap); };\n"
        "  globalThis._gravityDetachedDispatch = function(ev){ if(!ev||!(ev instanceof globalThis.Event)) throw new TypeError('dispatchEvent requires Event'); if(ev._dispatching||!ev._initialized) throw new DOMException('InvalidStateError','InvalidStateError'); ev._dispatching=true; ev.target=this; ev.srcElement=this; const path=[]; let cur=this; while(cur){ path.push(cur); cur=cur.parentNode; } ev._cp=path; const inShadow=path[path.length-1]&&path[path.length-1].nodeType===11&&('host' in path[path.length-1]); const prevEv=globalThis._gravityCurEv; globalThis._gravityCurEv=inShadow?undefined:ev; try{ for(let i=path.length-1;i>0&&!ev._stopped;i--){ const n=path[i]; ev.eventPhase=1; ev.currentTarget=n; const ls=(n._detLs&&n._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(l.cap){ if(l.once) n.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(n,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } } if(!ev._stopped){ ev.eventPhase=2; ev.currentTarget=this; const ls=(this._detLs&&this._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(l.once) this.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(this,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } if(ev.bubbles){ for(let i=1;i<path.length&&!ev._stopped;i++){ const n=path[i]; ev.eventPhase=3; ev.currentTarget=n; const ls=(n._detLs&&n._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(!l.cap){ if(l.once) n.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(n,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } } } } finally { globalThis._gravityCurEv=prevEv; ev.currentTarget=null; ev.eventPhase=0; ev._dispatching=false; } return !ev.defaultPrevented; };\n"
        "  globalThis.Node = function Node(){};\n"
        "  Object.assign(globalThis.Node, { ELEMENT_NODE:1, ATTRIBUTE_NODE:2, TEXT_NODE:3, CDATA_SECTION_NODE:4, ENTITY_REFERENCE_NODE:5, ENTITY_NODE:6, PROCESSING_INSTRUCTION_NODE:7, COMMENT_NODE:8, DOCUMENT_NODE:9, DOCUMENT_TYPE_NODE:10, DOCUMENT_FRAGMENT_NODE:11, NOTATION_NODE:12, DOCUMENT_POSITION_DISCONNECTED:1, DOCUMENT_POSITION_PRECEDING:2, DOCUMENT_POSITION_FOLLOWING:4, DOCUMENT_POSITION_CONTAINS:8, DOCUMENT_POSITION_CONTAINED_BY:16, DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC:32 });\n"
        "  Object.assign(globalThis.Node.prototype, globalThis.Node);\n"
        "  globalThis.Element = function Element(){};\n"
        "  Object.defineProperty(ep, 'constructor', { value: globalThis.Element, writable: true, configurable: true });\n"
        "  globalThis.Element.prototype = ep;\n"
        "  Object.setPrototypeOf(globalThis.Element.prototype, globalThis.Node.prototype);\n"
        "  globalThis.DocumentFragment = function DocumentFragment(){ return globalThis.document.createDocumentFragment(); };\n"
        "  globalThis.DocumentFragment.prototype = Object.create(globalThis.Node.prototype);\n"
        "  Object.defineProperty(globalThis.DocumentFragment.prototype, 'constructor', { value: globalThis.DocumentFragment, writable: true, configurable: true });\n"
        "  globalThis.CharacterData = class CharacterData extends globalThis.Node {};\n"
        "  globalThis.Text = function Text(data=''){ const n = globalThis.document.createTextNode(arguments.length ? String(data) : ''); Object.setPrototypeOf(n, globalThis.Text.prototype); return n; };\n"
        "  globalThis.Text.prototype = Object.create(globalThis.CharacterData.prototype);\n"
        "  Object.defineProperty(globalThis.Text.prototype, 'constructor', { value: globalThis.Text, writable: true, configurable: true });\n"
        "  globalThis.CDATASection = class CDATASection extends globalThis.Text {};\n"
        "  globalThis.ProcessingInstruction = class ProcessingInstruction extends globalThis.CharacterData {};\n"
        "  globalThis.Comment = function Comment(data=''){ const n = globalThis.document.createComment(arguments.length ? String(data) : ''); Object.setPrototypeOf(n, globalThis.Comment.prototype); return n; };\n"
        "  globalThis.Comment.prototype = Object.create(globalThis.CharacterData.prototype);\n"
        "  Object.defineProperty(globalThis.Comment.prototype, 'constructor', { value: globalThis.Comment, writable: true, configurable: true });\n"
        "  globalThis.Document = function Document(){ if(!(this instanceof Document)) throw new TypeError('Illegal constructor'); const d = globalThis._gravityNewDocument(true, 'application/xml'); Object.setPrototypeOf(d, globalThis.Document.prototype); return d; };\n"
        "  globalThis.Document.prototype = Object.create(globalThis.Node.prototype);\n"
        "  Object.defineProperty(globalThis.Document.prototype, 'constructor', { value: globalThis.Document, writable: true, configurable: true });\n"
        "  Object.defineProperty(globalThis.Document.prototype, Symbol.toStringTag, { value: 'Document', configurable: true });\n"
        "  globalThis.Document.prototype.location = null;\n"
        "  Object.setPrototypeOf(globalThis._gravityDetachedDocProto, globalThis.Document.prototype);\n"
        "  Object.setPrototypeOf(globalThis.document, globalThis.Document.prototype);\n"
        "  globalThis.XMLDocument = function XMLDocument(){ const d = globalThis._gravityNewDocument(true, 'application/xml'); Object.setPrototypeOf(d, globalThis.XMLDocument.prototype); return d; };\n"
        "  globalThis.XMLDocument.prototype = Object.create(globalThis.Document.prototype);\n"
        "  Object.defineProperty(globalThis.XMLDocument.prototype, 'constructor', { value: globalThis.XMLDocument, writable: true, configurable: true });\n"
        "  globalThis.DocumentType = class DocumentType extends globalThis.Node {};\n"
        "  globalThis.HTMLMediaElement = class HTMLMediaElement extends globalThis.HTMLElement {};\n"
        "  {\n"
        "    const mp = globalThis.HTMLMediaElement.prototype;\n"
        "    const _mMap = new WeakMap();\n"
        "    const _stalledKeys = new Map();\n"
        "    const MF_PAUSED = 1, MF_PLAYING = 2, MF_SEEKING = 4, MF_BUFFERING = 8, MF_STALLED = 16, MF_MUTED = 32, MF_MUTED_OVR = 64;\n"
        "    const _ms = el => { let s = _mMap.get(el); if (!s) { s = { paused: true, seeking: false, mutedOvr: false, mutedVal: false, readyState: 0, currentTime: 0, duration: 100, currentSrc: '', seq: 0, stalled: false }; _mMap.set(el, s); } return s; };\n"
        "    const _syncMF = el => {\n"
        "      const s = _ms(el);\n"
        "      let fv = s.paused ? MF_PAUSED : MF_PLAYING;\n"
        "      if (s.seeking) fv |= MF_SEEKING;\n"
        "      if (s.stalled) fv |= MF_STALLED;\n"
        "      if (s.mutedOvr) fv |= MF_MUTED_OVR | (s.mutedVal ? MF_MUTED : 0);\n"
        "      if (globalThis._gravitySetMediaFlags) globalThis._gravitySetMediaFlags(el, fv, MF_PAUSED|MF_PLAYING|MF_SEEKING|MF_BUFFERING|MF_STALLED|MF_MUTED|MF_MUTED_OVR);\n"
        "    };\n"
        "    globalThis._gravityResumeMediaKey = k => {\n"
        "      const el = _stalledKeys.get(k); _stalledKeys.delete(k); if (!el) return;\n"
        "      const s = _ms(el); s.stalled = false; s.readyState = 4; _syncMF(el);\n"
        "      globalThis.setTimeout(() => el.dispatchEvent(new globalThis.Event('timeupdate')), 0);\n"
        "    };\n"
        "    const _startLoad = (el, url) => {\n"
        "      const s = _ms(el); const seq = ++s.seq;\n"
        "      s.paused = true; s.readyState = 0; s.seeking = false; s.stalled = false; _syncMF(el);\n"
        "      if (!url) { s.currentSrc = ''; return; }\n"
        "      let abs = url; try { abs = new globalThis.URL(url, (globalThis.location && globalThis.location.href) || undefined).href; } catch(_){}\n"
        "      s.currentSrc = abs;\n"
        "      if (url.includes('stall-resume.py') && url.includes('video')) {\n"
        "        const km = url.match(/[?&]key=([^&]+)/); if (km) _stalledKeys.set(decodeURIComponent(km[1]), el);\n"
        "        globalThis.setTimeout(() => {\n"
        "          if (s.seq !== seq) return;\n"
        "          s.readyState = 2; s.stalled = true; _syncMF(el);\n"
        "          el.dispatchEvent(new globalThis.Event('waiting'));\n"
        "          el.dispatchEvent(new globalThis.Event('stalled'));\n"
        "        }, 0);\n"
        "        return;\n"
        "      }\n"
        "      const finish = () => {\n"
        "        if (s.seq !== seq) return;\n"
        "        s.readyState = 4; _syncMF(el);\n"
        "        el.dispatchEvent(new globalThis.Event('loadedmetadata'));\n"
        "        el.dispatchEvent(new globalThis.Event('canplay'));\n"
        "        if (!s.paused) { el.dispatchEvent(new globalThis.Event('play')); el.dispatchEvent(new globalThis.Event('playing')); }\n"
        "      };\n"
        "      if (globalThis.fetch) globalThis.fetch(abs).then(() => finish(), () => finish()); else globalThis.setTimeout(finish, 0);\n"
        "    };\n"
        "    Object.defineProperties(mp, {\n"
        "      paused: { get(){ return _ms(this).paused; }, configurable: true },\n"
        "      seeking: { get(){ return _ms(this).seeking; }, configurable: true },\n"
        "      readyState: { get(){ return _ms(this).readyState; }, configurable: true },\n"
        "      duration: { get(){ return _ms(this).readyState >= 1 ? _ms(this).duration : NaN; }, configurable: true },\n"
        "      currentSrc: { get(){ return this.hasAttribute('src') ? (_ms(this).currentSrc || this.getAttribute('src') || '') : ''; }, configurable: true },\n"
        "      src: { get(){ return this.getAttribute('src') || ''; }, set(v){ const sv = String(v == null ? '' : v); this.setAttribute('src', sv); _startLoad(this, sv); }, configurable: true },\n"
        "      muted: {\n"
        "        get(){ const s = _ms(this); return s.mutedOvr ? s.mutedVal : this.hasAttribute('muted'); },\n"
        "        set(v){ const s = _ms(this); s.mutedOvr = true; s.mutedVal = !!v; _syncMF(this); },\n"
        "        configurable: true\n"
        "      },\n"
        "      currentTime: {\n"
        "        get(){ return _ms(this).currentTime; },\n"
        "        set(v){ const s = _ms(this); const nt = Number(v); s.currentTime = Number.isFinite(nt) ? Math.max(0, nt) : 0; if (s.readyState >= 1) { const seq = s.seq; s.seeking = true; _syncMF(this); elDispatchSeek(this, s, seq); } },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "    function elDispatchSeek(el, s, seq){ globalThis.setTimeout(() => { if (s.seq !== seq) return; el.dispatchEvent(new globalThis.Event('seeking')); }, 0); }\n"
        "    mp.load = function(){ const s = _ms(this); s.paused = true; s.seeking = false; s.stalled = false; s.seq++; _syncMF(this); };\n"
        "    mp.play = function(){ const s = _ms(this); s.paused = false; _syncMF(this); if (s.readyState >= 2) { globalThis.setTimeout(() => { if (!_ms(this).paused) { this.dispatchEvent(new globalThis.Event('play')); this.dispatchEvent(new globalThis.Event('playing')); } }, 0); } return Promise.resolve(); };\n"
        "    mp.pause = function(){ const s = _ms(this); s.paused = true; _syncMF(this); this.dispatchEvent(new globalThis.Event('pause')); };\n"
        "  }\n"
        "  for (const hn of ['HTMLVideoElement','HTMLAudioElement']) { globalThis[hn] = class extends globalThis.HTMLMediaElement {}; }\n"
        "  for (const hn of ['HTMLHtmlElement','HTMLHeadElement','HTMLBodyElement','HTMLFrameSetElement','HTMLDirectoryElement','HTMLFontElement','HTMLFrameElement','HTMLLIElement','HTMLParamElement','HTMLDivElement','HTMLSpanElement','HTMLParagraphElement','HTMLAnchorElement','HTMLAreaElement','HTMLLinkElement','HTMLImageElement','HTMLIFrameElement','HTMLScriptElement','HTMLStyleElement','HTMLInputElement','HTMLTextAreaElement','HTMLButtonElement','HTMLFormElement','HTMLTableElement','HTMLTemplateElement','HTMLTitleElement','HTMLMetaElement','HTMLBaseElement','HTMLOutputElement','HTMLUListElement','HTMLOListElement','HTMLDListElement','HTMLPreElement','HTMLQuoteElement','HTMLHRElement','HTMLBRElement','HTMLCanvasElement','HTMLSelectElement','HTMLOptionElement','HTMLOptGroupElement','HTMLLabelElement','HTMLFieldSetElement','HTMLLegendElement','HTMLSourceElement','HTMLTrackElement','HTMLObjectElement','HTMLEmbedElement','HTMLMapElement','HTMLModElement','HTMLTableCaptionElement','HTMLTableColElement','HTMLTableRowElement','HTMLTableSectionElement','HTMLTableCellElement','HTMLDataElement','HTMLDataListElement','HTMLDetailsElement','HTMLDialogElement','HTMLMeterElement','HTMLPictureElement','HTMLProgressElement','HTMLSlotElement','HTMLTimeElement','HTMLHeadingElement']) { globalThis[hn] = class extends globalThis.HTMLElement {}; }\n"
        "  Object.defineProperties(globalThis.HTMLImageElement.prototype, {\n"
        "    src: { get(){ return this.getAttribute('src')||''; }, set(v){ this.setAttribute('src', String(v)); const el = this; globalThis.setTimeout(() => { if(globalThis._gravityNodeRect) globalThis._gravityNodeRect(el); const ev = new globalThis.Event('load'); el.dispatchEvent(ev); const ol = el.getAttribute('onload'); if(ol && !el._gravityOnloadRan){ el._gravityOnloadRan = true; try { (0, eval)(ol); } catch(_) {} } }, 0); }, enumerable:true, configurable:true },\n"
        "    alt: { get(){ return this.getAttribute('alt')||''; }, set(v){ this.setAttribute('alt', String(v)); }, enumerable:true, configurable:true },\n"
        "    width: { get(){ const v=parseInt(this.getAttribute('width')||'',10); return Number.isFinite(v)?v:0; }, set(v){ this.setAttribute('width', String(v)); }, enumerable:true, configurable:true },\n"
        "    height: { get(){ const v=parseInt(this.getAttribute('height')||'',10); return Number.isFinite(v)?v:0; }, set(v){ this.setAttribute('height', String(v)); }, enumerable:true, configurable:true }\n"
        "  });\n"
        "  Object.defineProperty(globalThis.HTMLIFrameElement.prototype, 'src', { get(){ return this.getAttribute('src')||''; }, set(v){ this.setAttribute('src', String(v)); }, enumerable:true, configurable:true });\n"
        "  globalThis.SVGElement = class SVGElement extends globalThis.Element {};\n"
        "  globalThis.DOMRect = DOMRectReadOnly;\n"
        "  globalThis.NodeList = globalThis._gravityNodeList || Array; globalThis.HTMLCollection = globalThis._gravityHTMLCollection || Array;\n"
        "  const _selObj = { _rs: [], get rangeCount(){ return this._rs.length; }, get isCollapsed(){ return this._rs.length===0 || this._rs[0].collapsed; }, get anchorNode(){ return this._rs[0]?this._rs[0].startContainer:null; }, get anchorOffset(){ return this._rs[0]?this._rs[0].startOffset:0; }, get focusNode(){ return this._rs[0]?this._rs[0].endContainer:null; }, get focusOffset(){ return this._rs[0]?this._rs[0].endOffset:0; }, getRangeAt(i){ if(i<0||i>=this._rs.length) throw new DOMException('IndexSizeError','IndexSizeError'); return this._rs[i]; }, addRange(r){ if(r) this._rs=[r]; }, removeAllRanges(){ this._rs=[]; }, collapse(n,o=0){ const r=document.createRange(); r.setStart(n,o); this._rs=[r]; }, collapseToStart(){ if(this._rs[0]) this._rs[0].collapse(true); }, collapseToEnd(){ if(this._rs[0]) this._rs[0].collapse(false); }, toString(){ return this._rs[0]?this._rs[0].toString():''; } };\n"
        "  globalThis.getSelection = () => _selObj; document.getSelection = () => _selObj; _gravityDetachedDocProto.getSelection = () => _selObj;\n"
        "  globalThis.StaticRange = class StaticRange extends (globalThis.AbstractRange) { constructor(init){ super(); if(!init||!init.startContainer||!init.endContainer||init.startOffset===undefined||init.endOffset===undefined) throw new TypeError(); if(init.startContainer.nodeType===2||init.startContainer.nodeType===10||init.endContainer.nodeType===2||init.endContainer.nodeType===10) throw new DOMException('InvalidNodeTypeError','InvalidNodeTypeError'); this.startContainer=init.startContainer; this.startOffset=init.startOffset>>>0; this.endContainer=init.endContainer; this.endOffset=init.endOffset>>>0; this.collapsed=(this.startContainer===this.endContainer&&this.startOffset===this.endOffset); } };\n"
        "  const _opaqueSym = Symbol('opaqueRangeToken');\n"
        "  const _ctrlOpaqueMap = new WeakMap();\n"
        "  globalThis._gravityHasOpaqueRanges = false;\n"
        "  const _isControlDispNone = el => { let c = el; while (c && c.nodeType === 1) { if (globalThis.getComputedStyle && globalThis.getComputedStyle(c).display === 'none') return true; c = c.parentElement || (c.parentNode && c.parentNode.host) || null; } return false; };\n"
        "  const _buildLineMetrics = (el, val) => {\n"
        "    const br = el.getBoundingClientRect ? el.getBoundingClientRect() : new DOMRectReadOnly(0,0,0,0);\n"
        "    const cs = globalThis.getComputedStyle ? globalThis.getComputedStyle(el) : null;\n"
        "    const padL = cs ? (parseFloat(cs.paddingLeft)||0) : 0, padR = cs ? (parseFloat(cs.paddingRight)||0) : 0;\n"
        "    const padT = cs ? (parseFloat(cs.paddingTop)||0) : 0, padB = cs ? (parseFloat(cs.paddingBottom)||0) : 0;\n"
        "    const bL = cs ? (parseFloat(cs.borderLeftWidth)||0) : 0, bR = cs ? (parseFloat(cs.borderRightWidth)||0) : 0;\n"
        "    const bT = cs ? (parseFloat(cs.borderTopWidth)||0) : 0, bB = cs ? (parseFloat(cs.borderBottomWidth)||0) : 0;\n"
        "    const fs = cs ? (parseFloat(cs.fontSize)||16) : 16;\n"
        "    let lh = cs ? parseFloat(cs.lineHeight) : NaN; if (!Number.isFinite(lh) || lh <= 0) lh = fs * 1.25;\n"
        "    const ff = cs ? String(cs.fontFamily||'').toLowerCase() : '';\n"
        "    const cwBase = ff.includes('monospace') ? (fs * 0.6) : (fs * 0.5);\n"
        "    const cx = br.left + bL + padL, cy = br.top + bT + padT;\n"
        "    const innerW = Math.max(cwBase * 2, (br.width > 0 ? br.width : 150) - bL - bR - padL - padR);\n"
        "    const sl = el.scrollLeft || 0, st = el.scrollTop || 0;\n"
        "    const isTa = (el.localName === 'textarea');\n"
        "    const ws = cs ? String(cs.whiteSpace||'normal') : 'normal';\n"
        "    const canWrap = isTa && ws !== 'pre' && ws !== 'nowrap';\n"
        "    const segs = []; let pos = 0;\n"
        "    while (pos <= val.length) {\n"
        "      const nl = val.indexOf('\\n', pos);\n"
        "      const end = (nl < 0) ? val.length : nl;\n"
        "      if (!canWrap || end === pos) {\n"
        "        segs.push({ s: pos, e: end, row: segs.length });\n"
        "      } else {\n"
        "        const maxC = Math.max(1, Math.floor(innerW / cwBase));\n"
        "        let lp = pos;\n"
        "        while (lp < end) { const ne = Math.min(end, lp + maxC); segs.push({ s: lp, e: ne, row: segs.length }); lp = ne; }\n"
        "      }\n"
        "      if (nl < 0) break;\n"
        "      pos = nl + 1;\n"
        "    }\n"
        "    const measureSeg = (s, e) => {\n"
        "      const clusters = []; let i = s, x = 0;\n"
        "      while (i < e) {\n"
        "        let n = 1; const c1 = val.charCodeAt(i);\n"
        "        if (c1 >= 0xD800 && c1 <= 0xDBFF && i + 1 < e) { const c2 = val.charCodeAt(i + 1); if (c2 >= 0xDC00 && c2 <= 0xDFFF) n = 2; }\n"
        "        const adv = cwBase * (n === 2 ? 1.5 : 1);\n"
        "        clusters.push({ s: i, e: i + n, x0: x, x1: x + adv });\n"
        "        x += adv; i += n;\n"
        "      }\n"
        "      return { clusters, totalW: x };\n"
        "    };\n"
        "    const xOfOffset = (m, s, off) => {\n"
        "      if (off <= s) return 0;\n"
        "      for (const cl of m.clusters) {\n"
        "        if (off <= cl.s) return cl.x0;\n"
        "        if (off < cl.e) return cl.x0;\n"
        "        if (off === cl.e) return cl.x1;\n"
        "      }\n"
        "      return m.totalW;\n"
        "    };\n"
        "    return { br, cx, cy, lh, sl, st, segs, measureSeg, xOfOffset, cwBase };\n"
        "  };\n"
        "  const _measureOpaqueRects = (el, startOff, endOff, wantCaret) => {\n"
        "    if (!el || !el.isConnected || _isControlDispNone(el)) return { rects: [], caret: new DOMRectReadOnly(0,0,0,0) };\n"
        "    const val = String(el.value || '');\n"
        "    const s0 = Math.max(0, Math.min(val.length, startOff)), e0 = Math.max(0, Math.min(val.length, endOff));\n"
        "    const lm = _buildLineMetrics(el, val);\n"
        "    if (s0 === e0) {\n"
        "      let chosen = lm.segs[lm.segs.length - 1] || { s: 0, e: 0, row: 0 };\n"
        "      for (const sg of lm.segs) { if (s0 >= sg.s && s0 <= sg.e) { chosen = sg; break; } }\n"
        "      const m = lm.measureSeg(chosen.s, chosen.e);\n"
        "      const rx = lm.xOfOffset(m, chosen.s, s0);\n"
        "      const x = Math.max(lm.br.left, Math.min(lm.br.right, lm.cx + rx - lm.sl));\n"
        "      const y = lm.cy + chosen.row * lm.lh - lm.st;\n"
        "      return { rects: [], caret: new DOMRectReadOnly(x, y, 0, lm.lh) };\n"
        "    }\n"
        "    const rects = [];\n"
        "    for (const sg of lm.segs) {\n"
        "      const ov0 = Math.max(s0, sg.s), ov1 = Math.min(e0, sg.e);\n"
        "      if (ov0 < ov1) {\n"
        "        const m = lm.measureSeg(sg.s, sg.e);\n"
        "        const x0 = lm.xOfOffset(m, sg.s, ov0), x1 = lm.xOfOffset(m, sg.s, ov1);\n"
        "        const w = Math.max(0, x1 - x0);\n"
        "        if (w > 0) rects.push(new DOMRectReadOnly(lm.cx + x0 - lm.sl, lm.cy + sg.row * lm.lh - lm.st, w, lm.lh));\n"
        "      } else if (e0 > s0 && s0 <= sg.s && e0 > sg.e && sg.s === sg.e) {\n"
        "        rects.push(new DOMRectReadOnly(lm.cx - lm.sl, lm.cy + sg.row * lm.lh - lm.st, Math.max(1, lm.cwBase * 0.5), lm.lh));\n"
        "      } else if (e0 > s0 && s0 === sg.e && e0 > sg.e && val.charCodeAt(sg.e) === 10 && sg.e === e0 - 1) {\n"
        "        const m = lm.measureSeg(sg.s, sg.e);\n"
        "        rects.push(new DOMRectReadOnly(lm.cx + m.totalW - lm.sl, lm.cy + sg.row * lm.lh - lm.st, Math.max(1, lm.cwBase * 0.5), lm.lh));\n"
        "      }\n"
        "    }\n"
        "    if (rects.length === 0 && e0 > s0) {\n"
        "      const firstSg = lm.segs[0] || { s:0, e:0, row:0 };\n"
        "      rects.push(new DOMRectReadOnly(lm.cx - lm.sl, lm.cy + firstSg.row * lm.lh - lm.st, Math.max(1, lm.cwBase), lm.lh));\n"
        "    }\n"
        "    return { rects, caret: null };\n"
        "  };\n"
        "  class OpaqueRange extends (globalThis.AbstractRange) {\n"
        "    constructor(tok, el, start, end) {\n"
        "      if (tok !== _opaqueSym) throw new TypeError('Illegal constructor');\n"
        "      super(); this._el = el; this._start = start; this._end = end; this._disconnected = false;\n"
        "    }\n"
        "    get startContainer() { return undefined; }\n"
        "    get endContainer() { return undefined; }\n"
        "    get startOffset() { return this._disconnected ? 0 : this._start; }\n"
        "    get endOffset() { return this._disconnected ? 0 : this._end; }\n"
        "    get collapsed() { return this._disconnected ? true : (this._start === this._end); }\n"
        "    disconnect() {\n"
        "      if (this._disconnected) return;\n"
        "      this._disconnected = true; this._start = 0; this._end = 0;\n"
        "      if (this._el) { const s = _ctrlOpaqueMap.get(this._el); if (s) s.delete(this); }\n"
        "    }\n"
        "    getClientRects() {\n"
        "      if (this._disconnected || this._start === this._end) return [];\n"
        "      return _measureOpaqueRects(this._el, this._start, this._end, false).rects;\n"
        "    }\n"
        "    getBoundingClientRect() {\n"
        "      if (this._disconnected) return new DOMRectReadOnly(0, 0, 0, 0);\n"
        "      const res = _measureOpaqueRects(this._el, this._start, this._end, true);\n"
        "      if (this._start === this._end) return res.caret || new DOMRectReadOnly(0, 0, 0, 0);\n"
        "      const rs = res.rects; if (!rs.length) return new DOMRectReadOnly(0, 0, 0, 0);\n"
        "      let x0 = rs[0].left, y0 = rs[0].top, x1 = rs[0].right, y1 = rs[0].bottom;\n"
        "      for (let i = 1; i < rs.length; i++) { x0 = Math.min(x0, rs[i].left); y0 = Math.min(y0, rs[i].top); x1 = Math.max(x1, rs[i].right); y1 = Math.max(y1, rs[i].bottom); }\n"
        "      return new DOMRectReadOnly(x0, y0, x1 - x0, y1 - y0);\n"
        "    }\n"
        "  }\n"
        "  globalThis.OpaqueRange = OpaqueRange;\n"
        "  globalThis._gravityRegisterOpaque = (el, s, e) => {\n"
        "    const r = new OpaqueRange(_opaqueSym, el, s, e);\n"
        "    let set = _ctrlOpaqueMap.get(el); if (!set) { set = new Set(); _ctrlOpaqueMap.set(el, set); }\n"
        "    set.add(r); globalThis._gravityHasOpaqueRanges = true; return r;\n"
        "  };\n"
        "  globalThis._gravityDisconnectOpaqueRanges = root => {\n"
        "    if (!root || typeof root !== 'object') return;\n"
        "    const walk = n => {\n"
        "      if (!n || n.nodeType !== 1) return;\n"
        "      const s = _ctrlOpaqueMap.get(n); if (s) { for (const r of Array.from(s)) r.disconnect(); }\n"
        "      for (let c = n.firstChild; c; c = c.nextSibling) walk(c);\n"
        "    };\n"
        "    walk(root);\n"
        "  };\n"
        "  globalThis._gravityUpdateOpaqueRanges = (el, off, delLen, insLen) => {\n"
        "    const s = _ctrlOpaqueMap.get(el); if (!s || !s.size) return;\n"
        "    const newLen = Math.max(0, String(el.value || '').length);\n"
        "    for (const r of s) {\n"
        "      if (r._disconnected) continue;\n"
        "      if (r._start > off && r._start <= off + delLen) r._start = off;\n"
        "      else if (r._start > off + delLen) r._start += (insLen - delLen);\n"
        "      if (r._end > off && r._end <= off + delLen) r._end = off;\n"
        "      else if (r._end > off + delLen) r._end += (insLen - delLen);\n"
        "      r._start = Math.max(0, Math.min(newLen, r._start));\n"
        "      r._end = Math.max(r._start, Math.min(newLen, r._end));\n"
        "    }\n"
        "  };\n"
        "  class Highlight extends Set {\n"
        "    constructor(...ranges){ super(ranges); this.priority = 0; this.type = 'highlight'; }\n"
        "  }\n"
        "  class HighlightRegistry extends Map {\n"
        "    highlightsFromPoint(x, y, options) {\n"
        "      const px = Number(x), py = Number(y);\n"
        "      const shRoots = (options && Array.isArray(options.shadowRoots)) ? options.shadowRoots : [];\n"
        "      const out = []; let seq = 0;\n"
        "      for (const [, hl] of this.entries()) {\n"
        "        const idx = seq++;\n"
        "        if (!hl) continue;\n"
        "        const matched = [];\n"
        "        for (const r of hl) {\n"
        "          if (!r || r._disconnected || r.collapsed) continue;\n"
        "          let hostNode = r._el ? r._el : r.startContainer;\n"
        "          if (!hostNode || !hostNode.isConnected) continue;\n"
        "          const rt = hostNode.getRootNode ? hostNode.getRootNode() : null;\n"
        "          if (rt && rt.nodeType === 11 && 'host' in rt && !shRoots.includes(rt)) continue;\n"
        "          const rs = r.getClientRects ? r.getClientRects() : [];\n"
        "          for (const rc of rs) {\n"
        "            if (px >= rc.left && px <= rc.right && py >= rc.top && py <= rc.bottom) { matched.push(r); break; }\n"
        "          }\n"
        "        }\n"
        "        if (matched.length > 0) out.push({ highlight: hl, ranges: matched, _prio: Number(hl.priority || 0), _seq: idx });\n"
        "      }\n"
        "      out.sort((a, b) => (b._prio !== a._prio) ? (b._prio - a._prio) : (b._seq - a._seq));\n"
        "      return out.map(e => ({ highlight: e.highlight, ranges: e.ranges }));\n"
        "    }\n"
        "  }\n"
        "  globalThis.Highlight = Highlight; globalThis.HighlightRegistry = HighlightRegistry;\n"
        "  const _hlReg = new HighlightRegistry();\n"
  "  globalThis.CSSStyleRule = class CSSStyleRule {}; globalThis.CSSRule = class CSSRule {};\n"
        "  const _cssEscape = s => {\n"
        "    const str = String(s); const len = str.length; let res = ''; const firstCU = str.charCodeAt(0);\n"
        "    for (let i = 0; i < len; i++) {\n"
        "      const cu = str.charCodeAt(i);\n"
        "      if (cu === 0x0000) { res += '\\uFFFD'; continue; }\n"
        "      if ((cu >= 0x0001 && cu <= 0x001F) || cu === 0x007F || (i === 0 && cu >= 0x0030 && cu <= 0x0039) || (i === 1 && cu >= 0x0030 && cu <= 0x0039 && firstCU === 0x002D)) {\n"
        "        res += '\\\\' + cu.toString(16) + ' '; continue;\n"
        "      }\n"
        "      if (i === 0 && len === 1 && cu === 0x002D) { res += '\\\\' + str.charAt(i); continue; }\n"
        "      if (cu >= 0x0080 || cu === 0x002D || cu === 0x005F || (cu >= 0x0030 && cu <= 0x0039) || (cu >= 0x0041 && cu <= 0x005A) || (cu >= 0x0061 && cu <= 0x007A)) { res += str.charAt(i); continue; }\n"
        "      res += '\\\\' + str.charAt(i);\n"
        "    }\n"
        "    return res;\n"
        "  };\n"
        "  const _toKebabCss = k => { const s = String(k); return s.startsWith('--') ? s : s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()); };\n"
        "  globalThis.CSS = {\n"
        "    supports(a, b){ if (arguments.length >= 2) return !!globalThis._gravityCssSupportsProp(_toKebabCss(a), String(b)); return !!globalThis._gravityCssSupportsCond(String(a)); },\n"
        "    registerProperty(def){\n"
        "      if(!def || typeof def !== 'object') throw new TypeError('PropertyDefinition required');\n"
        "      const name = String(def.name === undefined ? '' : def.name);\n"
        "      if(!name.startsWith('--') || /[\\s:;{}()\\[\\]\"']/.test(name)) throw new DOMException('Invalid property name', 'SyntaxError');\n"
        "      if(typeof def.inherits !== 'boolean') throw new TypeError('inherits must be boolean');\n"
        "      if(document._registeredPropNames && document._registeredPropNames.has(name)) throw new DOMException('Already registered', 'InvalidModificationError');\n"
        "      const syn = (def.syntax === undefined) ? '*' : String(def.syntax);\n"
        "      const escSyn = syn.replace(/\\\\/g, '\\\\\\\\').replace(/\"/g, '\\\\\"');\n"
        "      let rule = '@property ' + name + ' { syntax: \"' + escSyn + '\"; inherits: ' + (def.inherits ? 'true' : 'false') + ';';\n"
        "      if(def.initialValue !== undefined) rule += ' initial-value: ' + String(def.initialValue) + ';';\n"
        "      rule += ' }';\n"
        "      if(document._registeredPropNames) document._registeredPropNames.add(name);\n"
        "      if(document._registeredPropRules) document._registeredPropRules.push(rule);\n"
        "      if(document._syncAdoptedSheets) document._syncAdoptedSheets();\n"
        "    },\n"
        "    escape: _cssEscape, highlights: _hlReg\n"
        "  };\n"
  "  globalThis.NodeFilter = { SHOW_ALL:4294967295, SHOW_ELEMENT:1, SHOW_ATTRIBUTE:2, SHOW_TEXT:4, SHOW_CDATA_SECTION:8, SHOW_ENTITY_REFERENCE:16, SHOW_ENTITY:32, SHOW_PROCESSING_INSTRUCTION:64, SHOW_COMMENT:128, SHOW_DOCUMENT:256, SHOW_DOCUMENT_TYPE:512, SHOW_DOCUMENT_FRAGMENT:1024, SHOW_NOTATION:2048, FILTER_ACCEPT:1, FILTER_REJECT:2, FILTER_SKIP:3 };\n"
        /* CSSOM offsetParent is bound natively on Element.prototype via C++ host.get_offset_metrics */
        "  let curUrlStr = (globalThis.location && globalThis.location.href) ? String(globalThis.location.href) : 'about:blank';\n"
        "  globalThis._gravityCurHref = () => curUrlStr;\n"
        "  const _syncLocFrag = () => { if(globalThis._gravitySetTargetFrag && globalThis.location) globalThis._gravitySetTargetFrag(globalThis.location.hash||''); };\n"
        "  if (globalThis.location) {\n"
        "    let _curHash = String(globalThis.location.hash || '');\n"
        "    if (_curHash === '#') _curHash = '';\n"
        "    Object.defineProperty(globalThis.location, 'hash', {\n"
        "      get(){ return _curHash; },\n"
        "      set(v){ let s = String(v == null ? '' : v); if (s.startsWith('#')) s = s.slice(1); _curHash = s ? ('#' + s) : ''; try { const hi = curUrlStr.indexOf('#'); curUrlStr = (hi >= 0 ? curUrlStr.slice(0, hi) : curUrlStr) + _curHash; } catch(_){} _syncLocFrag(); },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  _syncLocFrag();\n"
        "  const syncLoc = u => { if(!u) return; try { const resolved = new URL(String(u), curUrlStr); curUrlStr = resolved.href; const rh = (resolved.hash === '#') ? '' : String(resolved.hash || ''); if(globalThis.location) { globalThis.location.href = resolved.href; globalThis.location.pathname = resolved.pathname; globalThis.location.search = resolved.search; globalThis.location.hash = rh; } _syncLocFrag(); }catch(_){} };\n"
        "  globalThis.history = {\n"
        "    get length(){ return globalThis._gravityHistoryLen(); },\n"
        "    get state(){ return globalThis._gravityHistoryState(); },\n"
        "    pushState(s, _, u){ globalThis._gravityHistoryPush(s, _, u); syncLoc(u); },\n"
        "    replaceState(s, _, u){ globalThis._gravityHistoryReplace(s, _, u); syncLoc(u); },\n"
        "    go(d){ globalThis._gravityHistoryGo(d|0); },\n"
        "    back(){ globalThis._gravityHistoryGo(-1); },\n"
        "    forward(){ globalThis._gravityHistoryGo(1); }\n"
        "  };\n"
        "  const _frameDomIfaces = ['HTMLHtmlElement','HTMLHeadElement','HTMLBodyElement','HTMLFrameSetElement','HTMLDirectoryElement','HTMLFontElement','HTMLFrameElement','HTMLLIElement','HTMLParamElement','HTMLDivElement','HTMLSpanElement','HTMLParagraphElement','HTMLAnchorElement','HTMLAreaElement','HTMLLinkElement','HTMLImageElement','HTMLIFrameElement','HTMLScriptElement','HTMLStyleElement','HTMLInputElement','HTMLTextAreaElement','HTMLButtonElement','HTMLFormElement','HTMLTableElement','HTMLTemplateElement','HTMLTitleElement','HTMLMetaElement','HTMLBaseElement','HTMLOutputElement','HTMLUListElement','HTMLOListElement','HTMLDListElement','HTMLPreElement','HTMLQuoteElement','HTMLHRElement','HTMLBRElement','HTMLCanvasElement','HTMLSelectElement','HTMLOptionElement','HTMLOptGroupElement','HTMLLabelElement','HTMLFieldSetElement','HTMLLegendElement','HTMLSourceElement','HTMLTrackElement','HTMLObjectElement','HTMLEmbedElement','HTMLMapElement','HTMLModElement','HTMLTableCaptionElement','HTMLTableColElement','HTMLTableRowElement','HTMLTableSectionElement','HTMLTableCellElement','HTMLDataElement','HTMLDataListElement','HTMLDetailsElement','HTMLDialogElement','HTMLMeterElement','HTMLPictureElement','HTMLProgressElement','HTMLSlotElement','HTMLTimeElement','HTMLHeadingElement','HTMLVideoElement','HTMLAudioElement','HTMLUnknownElement','SVGElement'];\n"
        "  const _createFrameWin = (el, docObj) => {\n"
        "    const fDoc = docObj || el.contentDocument;\n"
        "    const BaseSig = globalThis.AbortSignal;\n"
        "    class FrameAbortSignal extends BaseSig { static timeout(ms){ const s=new FrameAbortSignal(); const dur=Number(ms); globalThis.setTimeout(()=>{ if(el.isConnected) s._fireAbort(Object.assign(new Error('The operation timed out.'), {name:'TimeoutError'})); }, Number.isFinite(dur)&&dur>0?dur:0); return s; } }\n"
        "    class FrameEvent extends globalThis.Event {}\n"
        "    class FrameError extends globalThis.Error {};\n"
        "    class FrameTypeError extends globalThis.TypeError {};\n"
        "    class FrameReferenceError extends globalThis.ReferenceError {};\n"
        "    class FrameRangeError extends globalThis.RangeError {};\n"
        "    class FrameSyntaxError extends globalThis.SyntaxError {};\n"
        "    const _copyOwn = (src, dst) => { if(src) for(const k of Reflect.ownKeys(src)){ if(k!=='constructor') Object.defineProperty(dst, k, Object.getOwnPropertyDescriptor(src, k)); } };\n"
        "    function FrameNode(){}; FrameNode.prototype = Object.create(globalThis.Node.prototype); _copyOwn(globalThis.Node.prototype, FrameNode.prototype);\n"
        "    Object.defineProperty(FrameNode.prototype, 'constructor', { value: FrameNode, writable: true, configurable: true });\n"
        "    function FrameCharacterData(){}; FrameCharacterData.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.CharacterData.prototype, FrameCharacterData.prototype);\n"
        "    Object.defineProperty(FrameCharacterData.prototype, 'constructor', { value: FrameCharacterData, writable: true, configurable: true });\n"
        "    function FrameElement(){}; FrameElement.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.Element.prototype, FrameElement.prototype);\n"
        "    Object.defineProperty(FrameElement.prototype, 'constructor', { value: FrameElement, writable: true, configurable: true });\n"
        "    function FrameHTMLElement(){ if(globalThis._gravityPendingUpgrade){ const u=globalThis._gravityPendingUpgrade; globalThis._gravityPendingUpgrade=null; return u; } if(globalThis._gravityAllocCustom) return globalThis._gravityAllocCustom(new.target); }\n"
        "    FrameHTMLElement.prototype = Object.create(FrameElement.prototype); _copyOwn(globalThis.HTMLElement.prototype, FrameHTMLElement.prototype);\n"
        "    Object.defineProperty(FrameHTMLElement.prototype, 'constructor', { value: FrameHTMLElement, writable: true, configurable: true });\n"
        "    function FrameHTMLMediaElement(){}; FrameHTMLMediaElement.prototype = Object.create(FrameHTMLElement.prototype); _copyOwn(globalThis.HTMLMediaElement.prototype, FrameHTMLMediaElement.prototype);\n"
        "    Object.defineProperty(FrameHTMLMediaElement.prototype, 'constructor', { value: FrameHTMLMediaElement, writable: true, configurable: true });\n"
        "    function FrameDocumentFragment(){}; FrameDocumentFragment.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.DocumentFragment.prototype, FrameDocumentFragment.prototype);\n"
        "    Object.defineProperty(FrameDocumentFragment.prototype, 'constructor', { value: FrameDocumentFragment, writable: true, configurable: true });\n"
        "    function FrameShadowRoot(){}; FrameShadowRoot.prototype = Object.create(FrameDocumentFragment.prototype); _copyOwn(globalThis.ShadowRoot && globalThis.ShadowRoot.prototype, FrameShadowRoot.prototype);\n"
        "    Object.defineProperty(FrameShadowRoot.prototype, 'constructor', { value: FrameShadowRoot, writable: true, configurable: true });\n"
        "    function FrameText(){}; FrameText.prototype = Object.create(FrameCharacterData.prototype); _copyOwn(globalThis.Text.prototype, FrameText.prototype);\n"
        "    Object.defineProperty(FrameText.prototype, 'constructor', { value: FrameText, writable: true, configurable: true });\n"
        "    function FrameCDATASection(){}; FrameCDATASection.prototype = Object.create(FrameText.prototype); _copyOwn(globalThis.CDATASection.prototype, FrameCDATASection.prototype);\n"
        "    Object.defineProperty(FrameCDATASection.prototype, 'constructor', { value: FrameCDATASection, writable: true, configurable: true });\n"
        "    function FrameComment(){}; FrameComment.prototype = Object.create(FrameCharacterData.prototype); _copyOwn(globalThis.Comment.prototype, FrameComment.prototype);\n"
        "    Object.defineProperty(FrameComment.prototype, 'constructor', { value: FrameComment, writable: true, configurable: true });\n"
        "    function FrameDocumentType(){}; FrameDocumentType.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.DocumentType.prototype, FrameDocumentType.prototype);\n"
        "    Object.defineProperty(FrameDocumentType.prototype, 'constructor', { value: FrameDocumentType, writable: true, configurable: true });\n"
        "    function FrameProcessingInstruction(){}; FrameProcessingInstruction.prototype = Object.create(FrameCharacterData.prototype); _copyOwn(globalThis.ProcessingInstruction.prototype, FrameProcessingInstruction.prototype);\n"
        "    Object.defineProperty(FrameProcessingInstruction.prototype, 'constructor', { value: FrameProcessingInstruction, writable: true, configurable: true });\n"
        "    const cw = Object.create(globalThis, {\n"
        "      _gravityIsWinRealm:{ value:true, configurable:true },\n"
        "      _gravityCurEv:{ value:undefined, writable:true, configurable:true },\n"
        "      _gravityWinErrFn:{ value:null, writable:true, configurable:true },\n"
        "      document:{ get(){ return el.contentDocument || fDoc; }, configurable:true },\n"
        "      location:{\n"
        "        get(){ return { href: globalThis._gravityFrameUrl(el) }; },\n"
        "        set(v){\n"
        "          const s = String(v == null ? '' : v);\n"
        "          if (/^\\s*javascript:/i.test(s)) {\n"
        "            let fOrig = 'null';\n"
        "            try { const fu = globalThis._gravityFrameUrl(el); fOrig = (fu === 'about:blank' || fu === 'about:srcdoc') ? ((globalThis.location && globalThis.location.origin) || 'null') : new globalThis.URL(fu, globalThis.location.href).origin; } catch(_){}\n"
        "            const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null;\n"
        "            let incOrig = (globalThis.location && globalThis.location.origin) || 'null';\n"
        "            if (inc && inc._gravityFrameEl) {\n"
        "              try { const iu = globalThis._gravityFrameUrl(inc._gravityFrameEl); incOrig = (iu === 'about:blank' || iu === 'about:srcdoc') ? incOrig : new globalThis.URL(iu, globalThis.location.href).origin; } catch(_){}\n"
        "            }\n"
        "            if (fOrig === 'null' || incOrig === 'null' || fOrig !== incOrig) {\n"
        "              throw new globalThis.DOMException('Blocked cross-origin javascript: URL navigation', 'SecurityError');\n"
        "            }\n"
        "          }\n"
        "        },\n"
        "        configurable:true\n"
        "      },\n"
        "      Event:{ value: FrameEvent, configurable:true },\n"
        "      AbortSignal:{ value: FrameAbortSignal, configurable:true },\n"
        "      DOMException:{ value: globalThis.DOMException, configurable:true },\n"
        "      Node:{ value: FrameNode, configurable:true },\n"
        "      CharacterData:{ value: FrameCharacterData, configurable:true },\n"
        "      Element:{ value: FrameElement, configurable:true },\n"
        "      HTMLElement:{ value: FrameHTMLElement, configurable:true },\n"
        "      HTMLMediaElement:{ value: FrameHTMLMediaElement, configurable:true },\n"
        "      ShadowRoot:{ value: FrameShadowRoot, configurable:true },\n"
        "      DocumentFragment:{ value: FrameDocumentFragment, configurable:true },\n"
        "      Text:{ value: FrameText, configurable:true },\n"
        "      CDATASection:{ value: FrameCDATASection, configurable:true },\n"
        "      Comment:{ value: FrameComment, configurable:true },\n"
        "      DocumentType:{ value: FrameDocumentType, configurable:true },\n"
        "      ProcessingInstruction:{ value: FrameProcessingInstruction, configurable:true },\n"
        "      MutationObserver:{ value: globalThis.MutationObserver, configurable:true },\n"
        "      stop:{ value(){}, configurable:true },\n"
        "      postMessage:{ value(msg, to){ globalThis._gravityFramePost(el, false, msg, to); }, configurable:true },\n"
        "      event:{ get(){ return cw._gravityCurEv; }, configurable:true },\n"
        "      Error:{ value:FrameError, configurable:true },\n"
        "      TypeError:{ value:FrameTypeError, configurable:true },\n"
        "      ReferenceError:{ value:FrameReferenceError, configurable:true },\n"
        "      RangeError:{ value:FrameRangeError, configurable:true },\n"
        "      SyntaxError:{ value:FrameSyntaxError, configurable:true }\n"
        "    });\n"
        "    for (const hn of _frameDomIfaces) {\n"
        "      const parentP = (hn==='HTMLVideoElement'||hn==='HTMLAudioElement') ? FrameHTMLMediaElement.prototype : (hn==='SVGElement' ? FrameElement.prototype : FrameHTMLElement.prototype);\n"
        "      const Fc = function(){}; Fc.prototype = Object.create(parentP); _copyOwn(globalThis[hn] && globalThis[hn].prototype, Fc.prototype);\n"
        "      Object.defineProperty(Fc.prototype, 'constructor', { value: Fc, writable: true, configurable: true });\n"
        "      cw[hn] = Fc;\n"
        "    }\n"
        "    cw.DOMParser = function FrameDOMParser(){ this._p = new globalThis.DOMParser(); };\n"
        "    cw.DOMParser.prototype.parseFromString = function(s, t){ const d = this._p.parseFromString(s, t); if(d && (el.contentDocument||fDoc) && globalThis._gravityCopyDocRealm) globalThis._gravityCopyDocRealm(d, el.contentDocument||fDoc); return d; };\n"
        "    Object.defineProperty(cw, 'customElements', {\n"
        "      value: {\n"
        "        define(n, c, o){ const d=el.contentDocument||fDoc; if(d) return globalThis._gravityCeDefineInDoc(d, n, c, o); },\n"
        "        get(n){ const d=el.contentDocument||fDoc; return d ? globalThis._gravityCeGetInDoc(d, n) : undefined; },\n"
        "        whenDefined(n){ const d=el.contentDocument||fDoc; return d ? globalThis._gravityCeWhenDefinedInDoc(d, n) : Promise.reject(new Error('No document')); },\n"
        "        upgrade(r){ const d=el.contentDocument||fDoc; if(d && globalThis._gravityCeUpgradeInDoc) globalThis._gravityCeUpgradeInDoc(d, r); }\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "    const _childWins = () => { const d=el.contentDocument||fDoc; return d ? Array.from(d.querySelectorAll('iframe, frame')).map(f=>f.contentWindow).filter(Boolean) : []; };\n"
        "    Object.defineProperty(cw, 'length', { get(){ return _childWins().length; }, configurable:true });\n"
        "    const px = new Proxy(cw, {\n"
        "      get(t, p, r){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)){ const ws=_childWins(); const i=Number(p); return i<ws.length?ws[i]:undefined; } return Reflect.get(t, p, t); },\n"
        "      set(t, p, v, r){ return Reflect.set(t, p, v, t); },\n"
        "      has(t, p){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)){ return Number(p)<_childWins().length; } return p in t; }\n"
        "    });\n"
        "    cw.window = px; cw.self = px; cw.frames = px; cw.top = globalThis; cw.parent = globalThis;\n"
        "    Object.defineProperty(cw, 'innerWidth', { get(){ const d=el.contentDocument||fDoc; if(d&&d.documentElement) return d.documentElement.clientWidth||el.clientWidth||0; return el.clientWidth||0; }, configurable:true });\n"
        "    Object.defineProperty(cw, 'innerHeight', { get(){ const d=el.contentDocument||fDoc; if(d&&d.documentElement) return d.documentElement.clientHeight||el.clientHeight||0; return el.clientHeight||0; }, configurable:true });\n"
        "    px._gravityFrameEl = el;\n"
        "    px._gravityIsConnected = () => !!(el.isConnected && el.ownerDocument && el.ownerDocument.defaultView !== null);\n"
        "    if (globalThis.Navigation) {\n"
        "      cw.navigation = new globalThis.Navigation();\n"
        "      px._gravityAbortNavs = () => { if (cw.navigation && cw.navigation._abortOngoing) cw.navigation._abortOngoing(); };\n"
        "    }\n"
        "    cw.eval = function(code){\n"
        "      const res = globalThis._gravityWithInc(px, () => globalThis.eval(code));\n"
        "      if (typeof res === 'function') {\n"
        "        globalThis._gravityObjRealm.set(res, px);\n"
        "        const origFn = res;\n"
        "        const wrapped = function(...args){ return globalThis._gravityWithInc(px, () => origFn.apply(this, args)); };\n"
        "        globalThis._gravityObjRealm.set(wrapped, px);\n"
        "        return wrapped;\n"
        "      }\n"
        "      return res;\n"
        "    };\n"
        "    cw.Object = function FrameObject(...a){ const o = Reflect.construct(globalThis.Object, a, new.target===cw.Object?globalThis.Object:(new.target||globalThis.Object)); if(o&&typeof o==='object') globalThis._gravityObjRealm.set(o, px); return o; };\n"
        "    cw.Object.prototype = globalThis.Object.prototype;\n"
        "    cw.Function = function FrameFunction(...a){ const fn = new globalThis.Function(...a); globalThis._gravityObjRealm.set(fn, px); return fn; };\n"
        "    cw.Function.prototype = globalThis.Function.prototype;\n"
        "    cw.Proxy = function FrameProxy(t, h){ const p = new globalThis.Proxy(t, h); globalThis._gravityObjRealm.set(p, px); return p; };\n"
        "    cw.Proxy.revocable = (t, h) => { const res = globalThis.Proxy.revocable(t, h); globalThis._gravityObjRealm.set(res.proxy, px); return res; };\n"
        "    Object.defineProperty(cw, 'onerror', { get(){ return cw._gravityWinErrFn; }, set(fn){ cw._gravityWinErrFn = (typeof fn==='function')?fn:null; }, enumerable:true, configurable:true });\n"
        "    if (fDoc && globalThis._gravityRegisterDocRealm) globalThis._gravityRegisterDocRealm(fDoc, px);\n"
        "    return px;\n"
        "  };\n"
        "  const _origCdDesc = Object.getOwnPropertyDescriptor(ep, 'contentDocument');\n"
        "  if (_origCdDesc && _origCdDesc.get) {\n"
        "    Object.defineProperty(ep, 'contentDocument', {\n"
        "      get(){ const cd = _origCdDesc.get.call(this); if (cd && !this._gravityCw && this.isConnected) this._gravityCw = _createFrameWin(this, cd); return cd; },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  Object.defineProperty(ep, 'contentWindow', { get(){ const el=this; const cd=el.contentDocument; if(!el.isConnected || !el.ownerDocument || el.ownerDocument.defaultView===null || !cd) return null; if (!el._gravityCw) el._gravityCw = _createFrameWin(el, cd); return el._gravityCw; }, configurable: true });\n"
        "  Object.defineProperty(ep, 'srcdoc', { get(){ return this.getAttribute('srcdoc')||''; }, set(v){ globalThis._gravityFrameSetSrcdoc(this, String(v)); }, configurable: true });\n"
        "  globalThis.parent = Object.create(globalThis, { postMessage: { value(msg, to){ globalThis._gravityFramePost(null, true, msg, to); }, configurable: true } });\n"
        "  globalThis.open = function(){ const d = globalThis.document.implementation.createHTMLDocument(''); return { document: d, window: null, close(){}, closed: false }; };\n"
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
        "  class SharedWorker {\n"
        "    constructor(url, opts){\n"
        "      this.port = new MessagePort();\n"
        "      this._w = new Worker('__SHARED_WORKER__:' + String(url), opts);\n"
        "      this._w.onmessage = ev => this.port._deliver(ev.data);\n"
        "      this.port.postMessage = m => this._w.postMessage(m);\n"
        "    }\n"
        "  }\n"
        "  globalThis.Worker = Worker;\n"
        "  globalThis.SharedWorker = SharedWorker;\n"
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
        "      if (kind===0) { let src=null; if(workerObj && workerObj.nodeType===1){ src = workerObj._gravityCw || (workerObj.isConnected ? workerObj.contentWindow : null) || null; } else if(globalThis.parent && globalThis.parent!==globalThis){ src=globalThis.parent; } const ev=new MessageEvent('message', {data:payload, origin:originStr||'', source:src}); if(typeof globalThis.onmessage==='function') globalThis.onmessage(ev); const m0=globalThis._gravityWinChLs&&globalThis._gravityWinChLs.message?globalThis._gravityWinChLs.message:[]; for(const fn of m0.slice()) fn(ev); }\n"
        "      else if (kind===1 && workerObj) { workerObj._deliver(payload); }\n"
        "      else if (kind===2) { if(payload && typeof payload==='object' && payload.__gw_fetch_res){ const fr=payload.__gw_fetch_res; const cb=wfPending.get(fr.id); if(cb){ wfPending.delete(fr.id); if(fr.ok) cb.resolve(new Response(fr.body||'', {status:fr.status||200})); else cb.reject(new Error('Fetch blocked/failed')); } return; } const ev=new MessageEvent('message', {data:payload}); if(typeof globalThis.onmessage==='function') globalThis.onmessage(ev); const mls=globalThis._gravityWinChLs&&globalThis._gravityWinChLs.message?globalThis._gravityWinChLs.message:(globalThis._workerMsgLs||[]); for(const fn of mls.slice()) fn(ev); }\n"
        "      else if (kind===3) { if(originStr) syncLoc(originStr); const ev=new PopStateEvent('popstate', {state:payload}); if(typeof globalThis.onpopstate==='function') globalThis.onpopstate(ev); const cls=globalThis._gravityWinChLs&&globalThis._gravityWinChLs.popstate?globalThis._gravityWinChLs.popstate:[]; for(const fn of cls.slice()) fn(ev); }\n"
        "    }\n"
        "  );\n"
        "})(_gravityElProto);";
    JSValue br24 = JS_Eval(ctx, kPhase24BootJs.data(), kPhase24BootJs.size(),
                           "<gravity-boot-p24>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br24)) record_js_exception(vm);
    JS_FreeValue(ctx, br24);
    static constexpr std::string_view kObservableAndNavBootJs =
        "(function(){\n"
        "  const withInc = (w, fn) => globalThis._gravityWithInc ? globalThis._gravityWithInc(w, fn) : fn();\n"
        "  class Subscriber {\n"
        "    constructor(observer, signal, subInc){\n"
        "      this._obs = observer;\n"
        "      this._ctrl = new globalThis.AbortController();\n"
        "      this._teardowns = [];\n"
        "      this._active = true;\n"
        "      this._subInc = subInc;\n"
        "      if (signal) {\n"
        "        if (signal.aborted) {\n"
        "          this._close(true, signal.reason);\n"
        "        } else if (typeof signal.addEventListener === 'function') {\n"
        "          this._outerSig = signal;\n"
        "          this._outerAbort = () => this._close(true, signal.reason);\n"
        "          signal.addEventListener('abort', this._outerAbort, { once: true });\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    get active(){ return this._active; }\n"
        "    get signal(){ return this._ctrl.signal; }\n"
        "    addTeardown(fn){\n"
        "      if (typeof fn !== 'function') throw new TypeError('Teardown must be a function');\n"
        "      if (!this._active) { withInc(this._subInc, fn); return; }\n"
        "      this._teardowns.push(fn);\n"
        "    }\n"
        "    _close(aborted, reason){\n"
        "      if (!this._active) return;\n"
        "      this._active = false;\n"
        "      if (this._outerSig && this._outerAbort && typeof this._outerSig.removeEventListener === 'function') {\n"
        "        this._outerSig.removeEventListener('abort', this._outerAbort);\n"
        "      }\n"
        "      const tds = this._teardowns.splice(0, this._teardowns.length);\n"
        "      withInc(this._subInc, () => {\n"
        "        if (aborted && !this._ctrl.signal.aborted) this._ctrl.abort(reason);\n"
        "        for (let i = tds.length - 1; i >= 0; i--) {\n"
        "          try { tds[i](); } catch(e) { if (globalThis._gravityReportError) globalThis._gravityReportError(e, e && e.message); }\n"
        "        }\n"
        "      });\n"
        "    }\n"
        "    next(v){ if (!this._active) return; if (this._obs && typeof this._obs.next === 'function') this._obs.next(v); }\n"
        "    error(err){ if (!this._active) return; this._close(false); if (this._obs && typeof this._obs.error === 'function') this._obs.error(err); }\n"
        "    complete(){ if (!this._active) return; this._close(false); if (this._obs && typeof this._obs.complete === 'function') this._obs.complete(); }\n"
        "  }\n"
        "  Object.defineProperty(Subscriber.prototype, Symbol.toStringTag, { value: 'Subscriber', configurable: true });\n"
        "  globalThis.Subscriber = Subscriber;\n"
        "  class Observable {\n"
        "    constructor(cb){\n"
        "      if (typeof cb !== 'function') throw new TypeError('Observable callback must be a function');\n"
        "      this._cb = cb;\n"
        "    }\n"
        "    subscribe(observerOrFn = {}, options = {}){\n"
        "      const subInc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null;\n"
        "      let obs;\n"
        "      if (typeof observerOrFn === 'function') obs = { next: observerOrFn };\n"
        "      else if (observerOrFn && typeof observerOrFn === 'object') obs = observerOrFn;\n"
        "      else obs = {};\n"
        "      const sig = (options && typeof options === 'object') ? options.signal : undefined;\n"
        "      const sub = new Subscriber(obs, sig, subInc);\n"
        "      if (!sub.active) return;\n"
        "      try { this._cb(sub); } catch(err) { sub.error(err); }\n"
        "    }\n"
        "    static from(val){\n"
        "      if (val instanceof Observable) return val;\n"
        "      if (val != null && typeof val[Symbol.asyncIterator] === 'function') {\n"
        "        return new Observable(sub => {\n"
        "          const subInc = sub._subInc;\n"
        "          let done = false;\n"
        "          let iterator = null;\n"
        "          sub.addTeardown(() => {\n"
        "            if (!done && iterator != null) {\n"
        "              done = true;\n"
        "              withInc(subInc, () => {\n"
        "                const retFn = iterator.return;\n"
        "                if (typeof retFn === 'function') return retFn.call(iterator);\n"
        "              });\n"
        "            }\n"
        "          });\n"
        "          try {\n"
        "            iterator = val[Symbol.asyncIterator]();\n"
        "          } catch(err) { done = true; sub.error(err); return; }\n"
        "          if (!iterator || typeof iterator.next !== 'function') { done = true; sub.error(new TypeError('Invalid async iterator')); return; }\n"
        "          const pump = () => {\n"
        "            if (!sub.active || done) return;\n"
        "            let np;\n"
        "            try { np = Promise.resolve(iterator.next()); } catch(err) { done = true; sub.error(err); return; }\n"
        "            np.then(step => {\n"
        "              if (!sub.active || done) return;\n"
        "              if (step && step.done) { done = true; sub.complete(); return; }\n"
        "              sub.next(step ? step.value : undefined);\n"
        "              pump();\n"
        "            }, err => { if (!sub.active || done) return; done = true; sub.error(err); });\n"
        "          };\n"
        "          pump();\n"
        "        });\n"
        "      }\n"
        "      if (val != null && typeof val[Symbol.iterator] === 'function') {\n"
        "        return new Observable(sub => {\n"
        "          const subInc = sub._subInc;\n"
        "          let done = false;\n"
        "          let iterator = null;\n"
        "          sub.addTeardown(() => {\n"
        "            if (!done && iterator != null) {\n"
        "              done = true;\n"
        "              withInc(subInc, () => {\n"
        "                const retFn = iterator.return;\n"
        "                if (typeof retFn === 'function') return retFn.call(iterator);\n"
        "              });\n"
        "            }\n"
        "          });\n"
        "          try {\n"
        "            iterator = val[Symbol.iterator]();\n"
        "          } catch(err) { done = true; sub.error(err); return; }\n"
        "          if (!iterator || typeof iterator.next !== 'function') { done = true; sub.error(new TypeError('Invalid iterator')); return; }\n"
        "          try {\n"
        "            while (sub.active) {\n"
        "              const step = iterator.next();\n"
        "              if (step && step.done) { done = true; sub.complete(); break; }\n"
        "              sub.next(step ? step.value : undefined);\n"
        "            }\n"
        "          } catch(err) { if (!done) { done = true; sub.error(err); } }\n"
        "        });\n"
        "      }\n"
        "      throw new TypeError('Cannot convert value to Observable');\n"
        "    }\n"
        "    takeUntil(notifier){\n"
        "      const notifierObs = Observable.from(notifier);\n"
        "      return new Observable(sub => {\n"
        "        const ctrl = new globalThis.AbortController();\n"
        "        const linked = globalThis.AbortSignal.any ? globalThis.AbortSignal.any([sub.signal, ctrl.signal]) : sub.signal;\n"
        "        notifierObs.subscribe({ next(){ ctrl.abort(); sub.complete(); }, error(){ ctrl.abort(); sub.complete(); } }, { signal: linked });\n"
        "        if (sub.active) this.subscribe({ next: v => sub.next(v), error: e => sub.error(e), complete: () => sub.complete() }, { signal: linked });\n"
        "      });\n"
        "    }\n"
        "    map(mapper){ if(typeof mapper!=='function') throw new TypeError(); return new Observable(sub => { let idx=0; this.subscribe({ next: v => { try{ sub.next(mapper(v, idx++)); }catch(e){ sub.error(e); } }, error: e => sub.error(e), complete: () => sub.complete() }, { signal: sub.signal }); }); }\n"
        "    filter(pred){ if(typeof pred!=='function') throw new TypeError(); return new Observable(sub => { let idx=0; this.subscribe({ next: v => { try{ if(pred(v, idx++)) sub.next(v); }catch(e){ sub.error(e); } }, error: e => sub.error(e), complete: () => sub.complete() }, { signal: sub.signal }); }); }\n"
        "    take(amount){ const lim = Number(amount); return new Observable(sub => { let rem = lim; if (!(rem > 0)) { sub.complete(); return; } this.subscribe({ next: v => { sub.next(v); rem--; if (rem <= 0) sub.complete(); }, error: e => sub.error(e), complete: () => sub.complete() }, { signal: sub.signal }); }); }\n"
        "    drop(amount){ const lim = Number(amount); return new Observable(sub => { let rem = lim > 0 ? lim : 0; this.subscribe({ next: v => { if (rem > 0) rem--; else sub.next(v); }, error: e => sub.error(e), complete: () => sub.complete() }, { signal: sub.signal }); }); }\n"
        "    flatMap(mapper){ if(typeof mapper!=='function') throw new TypeError(); return new Observable(sub => { let idx=0, outerDone=false, activeInner=0; const checkDone=()=>{ if(outerDone && activeInner===0) sub.complete(); }; this.subscribe({ next: v => { let inner; try{ inner = Observable.from(mapper(v, idx++)); }catch(e){ sub.error(e); return; } activeInner++; inner.subscribe({ next: iv => sub.next(iv), error: e => sub.error(e), complete: () => { activeInner--; checkDone(); } }, { signal: sub.signal }); }, error: e => sub.error(e), complete: () => { outerDone=true; checkDone(); } }, { signal: sub.signal }); }); }\n"
        "    switchMap(mapper){ if(typeof mapper!=='function') throw new TypeError(); return new Observable(sub => { let idx=0, outerDone=false, curCtrl=null; this.subscribe({ next: v => { if(curCtrl) curCtrl.abort(); curCtrl = new globalThis.AbortController(); const myCtrl = curCtrl; let inner; try{ inner = Observable.from(mapper(v, idx++)); }catch(e){ sub.error(e); return; } const sig = globalThis.AbortSignal.any ? globalThis.AbortSignal.any([sub.signal, myCtrl.signal]) : myCtrl.signal; inner.subscribe({ next: iv => sub.next(iv), error: e => sub.error(e), complete: () => { if(curCtrl===myCtrl) curCtrl=null; if(outerDone && !curCtrl) sub.complete(); } }, { signal: sig }); }, error: e => sub.error(e), complete: () => { outerDone=true; if(!curCtrl) sub.complete(); } }, { signal: sub.signal }); }); }\n"
        "    ['catch'](cb){ if(typeof cb!=='function') throw new TypeError(); return new Observable(sub => { this.subscribe({ next: v => sub.next(v), complete: () => sub.complete(), error: e => { try{ Observable.from(cb(e)).subscribe({ next: v => sub.next(v), error: e2 => sub.error(e2), complete: () => sub.complete() }, { signal: sub.signal }); }catch(e2){ sub.error(e2); } } }, { signal: sub.signal }); }); }\n"
        "    ['finally'](cb){ if(typeof cb!=='function') throw new TypeError(); return new Observable(sub => { sub.addTeardown(cb); this.subscribe({ next: v => sub.next(v), error: e => sub.error(e), complete: () => sub.complete() }, { signal: sub.signal }); }); }\n"
        "    inspect(ins){ const o = typeof ins === 'function' ? { next: ins } : (ins || {}); return new Observable(sub => { if(o.subscribe) try{ o.subscribe(); }catch(e){ sub.error(e); return; } this.subscribe({ next: v => { if(o.next) try{ o.next(v); }catch(e){ sub.error(e); return; } sub.next(v); }, error: e => { if(o.error) try{ o.error(e); }catch(e2){ sub.error(e2); return; } sub.error(e); }, complete: () => { if(o.complete) try{ o.complete(); }catch(e){ sub.error(e); return; } sub.complete(); } }, { signal: sub.signal }); }); }\n"
        "    toArray(opts = {}){ const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null; return new Promise((resolve, reject) => { const arr = []; const sig = opts && opts.signal; if (sig && sig.aborted) { reject(sig.reason); return; } if (sig) sig.addEventListener('abort', () => reject(sig.reason), { once: true }); this.subscribe({ next: v => arr.push(v), error: e => reject(e), complete: () => withInc(inc, () => resolve(arr)) }, opts); }); }\n"
        "    forEach(cb, opts = {}){ const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null; if(typeof cb!=='function') return Promise.reject(new TypeError()); return new Promise((resolve, reject) => { let i=0; const ctrl = new globalThis.AbortController(); const sig = (opts&&opts.signal&&globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([opts.signal, ctrl.signal]) : ctrl.signal; this.subscribe({ next: v => { try{ cb(v, i++); }catch(e){ ctrl.abort(e); reject(e); } }, error: e => reject(e), complete: () => withInc(inc, () => resolve()) }, { signal: sig }); }); }\n"
        "    every(pred, opts = {}){ const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null; if(typeof pred!=='function') return Promise.reject(new TypeError()); return new Promise((resolve, reject) => { let i=0; const ctrl = new globalThis.AbortController(); const sig = (opts&&opts.signal&&globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([opts.signal, ctrl.signal]) : ctrl.signal; this.subscribe({ next: v => { try{ if(!pred(v, i++)){ ctrl.abort(); withInc(inc, () => resolve(false)); } }catch(e){ ctrl.abort(e); reject(e); } }, error: e => reject(e), complete: () => withInc(inc, () => resolve(true)) }, { signal: sig }); }); }\n"
        "    some(pred, opts = {}){ const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null; if(typeof pred!=='function') return Promise.reject(new TypeError()); return new Promise((resolve, reject) => { let i=0; const ctrl = new globalThis.AbortController(); const sig = (opts&&opts.signal&&globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([opts.signal, ctrl.signal]) : ctrl.signal; this.subscribe({ next: v => { try{ if(pred(v, i++)){ ctrl.abort(); withInc(inc, () => resolve(true)); } }catch(e){ ctrl.abort(e); reject(e); } }, error: e => reject(e), complete: () => withInc(inc, () => resolve(false)) }, { signal: sig }); }); }\n"
        "    find(pred, opts = {}){ const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null; if(typeof pred!=='function') return Promise.reject(new TypeError()); return new Promise((resolve, reject) => { let i=0; const ctrl = new globalThis.AbortController(); const sig = (opts&&opts.signal&&globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([opts.signal, ctrl.signal]) : ctrl.signal; this.subscribe({ next: v => { try{ if(pred(v, i++)){ ctrl.abort(); withInc(inc, () => { try { resolve(v); } catch(err) { reject(err); } }); } }catch(e){ ctrl.abort(e); reject(e); } }, error: e => reject(e), complete: () => withInc(inc, () => resolve(undefined)) }, { signal: sig }); }); }\n"
        "    first(opts = {}){\n"
        "      const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null;\n"
        "      return new Promise((resolve, reject) => {\n"
        "        const outerSig = opts && opts.signal;\n"
        "        if (outerSig && outerSig.aborted) { reject(outerSig.reason); return; }\n"
        "        const ctrl = new globalThis.AbortController();\n"
        "        let settled = false;\n"
        "        if (outerSig && typeof outerSig.addEventListener === 'function') {\n"
        "          outerSig.addEventListener('abort', () => { if (!settled) { settled = true; reject(outerSig.reason); } }, { once: true });\n"
        "        }\n"
        "        const sig = (outerSig && globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([outerSig, ctrl.signal]) : ctrl.signal;\n"
        "        this.subscribe({\n"
        "          next: v => {\n"
        "            if (settled) return;\n"
        "            settled = true;\n"
        "            ctrl.abort();\n"
        "            withInc(inc, () => { try { resolve(v); } catch(err) { reject(err); } });\n"
        "          },\n"
        "          error: e => { if (!settled) { settled = true; reject(e); } },\n"
        "          complete: () => { if (!settled) { settled = true; reject(new RangeError('Observable completed without emitting a value')); } }\n"
        "        }, { signal: sig });\n"
        "      });\n"
        "    }\n"
        "    last(opts = {}){\n"
        "      const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null;\n"
        "      return new Promise((resolve, reject) => {\n"
        "        const outerSig = opts && opts.signal;\n"
        "        if (outerSig && outerSig.aborted) { reject(outerSig.reason); return; }\n"
        "        let hasVal = false, lastVal;\n"
        "        if (outerSig && typeof outerSig.addEventListener === 'function') {\n"
        "          outerSig.addEventListener('abort', () => reject(outerSig.reason), { once: true });\n"
        "        }\n"
        "        this.subscribe({\n"
        "          next: v => { hasVal = true; lastVal = v; },\n"
        "          error: e => reject(e),\n"
        "          complete: () => {\n"
        "            if (!hasVal) { reject(new RangeError('Observable completed without emitting a value')); return; }\n"
        "            withInc(inc, () => { try { resolve(lastVal); } catch(err) { reject(err); } });\n"
        "          }\n"
        "        }, opts);\n"
        "      });\n"
        "    }\n"
        "    reduce(reducer, initVal, opts = {}){\n"
        "      const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null;\n"
        "      if (typeof reducer !== 'function') return Promise.reject(new TypeError());\n"
        "      const hasInit = arguments.length >= 2;\n"
        "      return new Promise((resolve, reject) => {\n"
        "        let acc = initVal, initialized = hasInit, idx = 0;\n"
        "        const ctrl = new globalThis.AbortController();\n"
        "        const sig = (opts&&opts.signal&&globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([opts.signal, ctrl.signal]) : ctrl.signal;\n"
        "        this.subscribe({\n"
        "          next: v => { try { if (!initialized) { acc = v; initialized = true; } else { acc = reducer(acc, v, idx); } idx++; } catch(e) { ctrl.abort(e); reject(e); } },\n"
        "          error: e => reject(e),\n"
        "          complete: () => { if (!initialized) reject(new TypeError('Reduce of empty Observable with no initial value')); else withInc(inc, () => resolve(acc)); }\n"
        "        }, { signal: sig });\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  Object.defineProperty(Observable.prototype, Symbol.toStringTag, { value: 'Observable', configurable: true });\n"
        "  globalThis.Observable = Observable;\n"
        "  globalThis.EventTarget.prototype.when = function(type, options = {}){\n"
        "    if (arguments.length < 1) throw new TypeError('EventTarget.when requires type');\n"
        "    const target = this;\n"
        "    const evType = String(type);\n"
        "    const passive = !!(options && options.passive);\n"
        "    return new Observable(subscriber => {\n"
        "      const handler = ev => { subscriber.next(ev); };\n"
        "      const lOpts = { passive, signal: subscriber.signal };\n"
        "      target.addEventListener(evType, handler, lOpts);\n"
        "      subscriber.addTeardown(() => target.removeEventListener(evType, handler, lOpts));\n"
        "    });\n"
        "  };\n"
        "  class NavigateEvent extends globalThis.Event {\n"
        "    constructor(type, init = {}){\n"
        "      super(type, { bubbles: false, cancelable: init.cancelable !== undefined ? !!init.cancelable : true });\n"
        "      this.navigationType = init.navigationType || 'push';\n"
        "      this.destination = init.destination || { url: String((globalThis.location && globalThis.location.href) || ''), key: '', id: '', index: 0, sameDocument: true };\n"
        "      this.canIntercept = init.canIntercept !== undefined ? !!init.canIntercept : true;\n"
        "      this.userInitiated = !!init.userInitiated;\n"
        "      this.hashChange = !!init.hashChange;\n"
        "      this.signal = init.signal || new globalThis.AbortController().signal;\n"
        "      this.info = init.info;\n"
        "      this._handlers = [];\n"
        "    }\n"
        "    intercept(options = {}){\n"
        "      if (!this.canIntercept) throw new globalThis.DOMException('Navigation cannot be intercepted', 'InvalidStateError');\n"
        "      if (options && typeof options.handler === 'function') this._handlers.push(options.handler);\n"
        "    }\n"
        "  }\n"
        "  class Navigation extends globalThis.EventTarget {\n"
        "    constructor(){ super(); this._curCtrl = null; }\n"
        "    _abortOngoing(reason){\n"
        "      if (this._curCtrl) {\n"
        "        const c = this._curCtrl;\n"
        "        this._curCtrl = null;\n"
        "        c.abort(reason || new globalThis.DOMException('Navigation was aborted', 'AbortError'));\n"
        "      }\n"
        "    }\n"
        "    navigate(url, options = {}){\n"
        "      this._abortOngoing();\n"
        "      const ctrl = new globalThis.AbortController();\n"
        "      this._curCtrl = ctrl;\n"
        "      let destUrl = String(url == null ? '' : url);\n"
        "      try { destUrl = new globalThis.URL(destUrl, (globalThis.location && globalThis.location.href) || undefined).href; } catch(_){}\n"
        "      const ev = new NavigateEvent('navigate', {\n"
        "        cancelable: true,\n"
        "        canIntercept: true,\n"
        "        signal: ctrl.signal,\n"
        "        destination: { url: destUrl, key: '', id: '', index: 0, sameDocument: true },\n"
        "        info: options && options.info\n"
        "      });\n"
        "      this.dispatchEvent(ev);\n"
        "      let fin = Promise.resolve();\n"
        "      if (!ev.defaultPrevented && ev._handlers.length > 0) {\n"
        "        fin = Promise.all(ev._handlers.map(h => Promise.resolve().then(() => h()))).then(() => {\n"
        "          if (this._curCtrl === ctrl) this._curCtrl = null;\n"
        "        }, e => { if (this._curCtrl === ctrl) this._curCtrl = null; throw e; });\n"
        "      } else {\n"
        "        if (this._curCtrl === ctrl) this._curCtrl = null;\n"
        "      }\n"
        "      return { committed: Promise.resolve(), finished: fin };\n"
        "    }\n"
        "  }\n"
        "  globalThis.NavigateEvent = NavigateEvent;\n"
        "  globalThis.Navigation = Navigation;\n"
        "  globalThis.navigation = new Navigation();\n"
        "  globalThis._gravityAbortNavs = () => { if (globalThis.navigation && globalThis.navigation._abortOngoing) globalThis.navigation._abortOngoing(); };\n"
        "  if (!globalThis._gravityIsWorkerCtx) {\n"
        "    globalThis.postMessage = function(msg, targetOriginOrOpts){\n"
        "      const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null;\n"
        "      if (inc && inc._gravityIsConnected && !inc._gravityIsConnected()) return;\n"
        "      let to = '*';\n"
        "      if (typeof targetOriginOrOpts === 'string') to = targetOriginOrOpts;\n"
        "      else if (targetOriginOrOpts && typeof targetOriginOrOpts === 'object' && targetOriginOrOpts.targetOrigin) to = String(targetOriginOrOpts.targetOrigin);\n"
        "      const myOrig = (globalThis.location && globalThis.location.origin) || '';\n"
        "      if (to !== '*' && to !== '/' && to !== myOrig) return;\n"
        "      let cloned = msg;\n"
        "      try { cloned = JSON.parse(JSON.stringify(msg)); } catch(_){}\n"
        "      const srcWin = inc || globalThis;\n"
        "      let incOrig = myOrig;\n"
        "      if (inc && inc._gravityFrameEl) {\n"
        "        try { const fu = globalThis._gravityFrameUrl(inc._gravityFrameEl); incOrig = (fu === 'about:blank' || fu === 'about:srcdoc') ? myOrig : new globalThis.URL(fu, globalThis.location.href).origin; } catch(_){}\n"
        "      }\n"
        "      globalThis.queueMicrotask(() => {\n"
        "        const ev = new globalThis.MessageEvent('message', { data: cloned, origin: incOrig, source: srcWin });\n"
        "        if (typeof globalThis.onmessage === 'function') globalThis.onmessage(ev);\n"
        "        const m0 = (globalThis._gravityWinChLs && globalThis._gravityWinChLs.message) ? globalThis._gravityWinChLs.message : [];\n"
        "        for (const fn of m0.slice()) fn(ev);\n"
        "      });\n"
        "    };\n"
        "  }\n"
        "})();";
    JSValue brobs = JS_Eval(ctx, kObservableAndNavBootJs.data(), kObservableAndNavBootJs.size(),
                            "<gravity-boot-observable>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(brobs)) record_js_exception(vm);
    JS_FreeValue(ctx, brobs);
    std::string boot_extras;
    boot_extras.reserve(kBootDomExtrasPart1Js.size() + kBootDomExtrasPart2Js.size());
    boot_extras.append(kBootDomExtrasPart1Js);
    boot_extras.append(kBootDomExtrasPart2Js);
    JSValue br_ex = JS_Eval(ctx, boot_extras.data(), boot_extras.size(),
                            "<gravity-boot-extras>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br_ex)) record_js_exception(vm);
    JS_FreeValue(ctx, br_ex);
    static constexpr std::string_view kBootDomTraversalPart1aJs =
        "(function(ddProto, ep){\n"
        "  const cpDesc = (src, dst, ks) => { for(const k of ks){ const d=Object.getOwnPropertyDescriptor(src,k); if(d) Object.defineProperty(dst,k,d); } };\n"
        "  cpDesc(ep, globalThis.Node.prototype, ['appendChild','removeChild','insertBefore','replaceChild','cloneNode','contains','normalize','isSameNode','isEqualNode','compareDocumentPosition','getRootNode','hasChildNodes','isConnected','parentNode','parentElement','firstChild','lastChild','previousSibling','nextSibling','childNodes','textContent','nodeValue','ownerDocument','nodeType','nodeName','addEventListener','removeEventListener','dispatchEvent']);\n"
        "  Object.setPrototypeOf(globalThis.Node.prototype, globalThis.EventTarget.prototype);\n"
        "  if (globalThis.AbortSignal) { Object.setPrototypeOf(globalThis.AbortSignal.prototype, globalThis.EventTarget.prototype); globalThis.AbortSignal.prototype.dispatchEvent = globalThis.EventTarget.prototype.dispatchEvent; globalThis.AbortSignal.prototype.addEventListener = function(t, fn, o){ globalThis.EventTarget.prototype.addEventListener.call(this, t, fn, o); }; globalThis.AbortSignal.prototype.removeEventListener = function(t, fn, o){ globalThis.EventTarget.prototype.removeEventListener.call(this, t, fn, o); }; const origFA=globalThis.AbortSignal.prototype._fireAbort; globalThis.AbortSignal.prototype._fireAbort = function(r){ if(this.aborted) return; this.aborted=true; this.reason=(r!==undefined)?r:new DOMException('The operation was aborted', 'AbortError'); const ev=new globalThis.Event('abort'); if(typeof this.onabort==='function'){ try{ this.onabort(ev); }catch(_){} } this.dispatchEvent(ev); }; }\n"
        "  Object.defineProperty(ep, Symbol.unscopables, { value: { __proto__:null, before:true, after:true, replaceWith:true, remove:true, prepend:true, append:true, replaceChildren:true }, configurable: true });\n"
        "  Object.defineProperty(globalThis.Document.prototype, Symbol.unscopables, { value: { __proto__:null, prepend:true, append:true, replaceChildren:true }, configurable: true });\n"
        "  Object.defineProperty(globalThis.CharacterData.prototype, Symbol.unscopables, { value: { __proto__:null, before:true, after:true, replaceWith:true, remove:true }, configurable: true });\n"
        "  Object.defineProperty(globalThis.DocumentType.prototype, Symbol.unscopables, { value: { __proto__:null, before:true, after:true, replaceWith:true, remove:true }, configurable: true });\n"
        "  Object.defineProperty(globalThis.DocumentFragment.prototype, Symbol.unscopables, { value: { __proto__:null, prepend:true, append:true, replaceChildren:true }, configurable: true });\n"
        "  Object.defineProperty(globalThis.Node.prototype, 'baseURI', { get(){\n"
        "    const d = this.nodeType === 9 ? this : (this.ownerDocument || document);\n"
        "    const rawUrl = (d && d.URL) ? String(d.URL) : 'about:blank';\n"
        "    const b = d && d.querySelector ? d.querySelector('base[href]') : null;\n"
        "    if (b) { try { return new URL(b.getAttribute('href'), rawUrl).href; } catch(_) {} }\n"
        "    return rawUrl;\n"
        "  }, configurable: true });\n"
        "  const _XMLNS_NS = 'http://www.w3.org/2000/xmlns/'; const _XML_NS = 'http://www.w3.org/XML/1998/namespace';\n"
        "  const _locateNs = (el, pfx) => {\n"
        "    if (!el || el.nodeType !== 1) return null;\n"
        "    if (el.namespaceURI !== null && el.prefix === pfx) return el.namespaceURI;\n"
        "    const attrs = el.attributes;\n"
        "    if (attrs) { for (let i = 0; i < attrs.length; i++) { const a = attrs[i]; if (a && a.namespaceURI === _XMLNS_NS) { if (pfx === null && a.localName === 'xmlns' && a.prefix === null) return a.value === '' ? null : a.value; if (pfx !== null && a.prefix === 'xmlns' && a.localName === pfx) return a.value === '' ? null : a.value; } } }\n"
        "    if (el.parentElement) return _locateNs(el.parentElement, pfx);\n"
        "    if (pfx === 'xml') return _XML_NS;\n"
        "    if (pfx === 'xmlns') return _XMLNS_NS;\n"
        "    return null;\n"
        "  };\n"
        "  const _locatePrefix = (el, ns) => {\n"
        "    if (!el || el.nodeType !== 1) return null;\n"
        "    if (el.namespaceURI === ns && el.prefix !== null) return el.prefix;\n"
        "    const attrs = el.attributes;\n"
        "    if (attrs) { for (let i = 0; i < attrs.length; i++) { const a = attrs[i]; if (a && a.namespaceURI === _XMLNS_NS && a.prefix === 'xmlns' && a.value === ns && _locateNs(el, a.localName) === ns) return a.localName; } }\n"
        "    return el.parentElement ? _locatePrefix(el.parentElement, ns) : null;\n"
        "  };\n"
        "  globalThis.Node.prototype.lookupNamespaceURI = function(prefix){\n"
        "    const p = (prefix === undefined || prefix === null || prefix === '') ? null : String(prefix);\n"
        "    switch (this.nodeType) {\n"
        "      case 1: return _locateNs(this, p);\n"
        "      case 9: return this.documentElement ? _locateNs(this.documentElement, p) : null;\n"
        "      case 10: case 11: return null;\n"
        "      case 2: return this.ownerElement ? _locateNs(this.ownerElement, p) : null;\n"
        "      default: return this.parentElement ? _locateNs(this.parentElement, p) : null;\n"
        "    }\n"
        "  };\n"
        "  globalThis.Node.prototype.isDefaultNamespace = function(ns){\n"
        "    const n = (ns === undefined || ns === null || ns === '') ? null : String(ns);\n"
        "    return this.lookupNamespaceURI(null) === n;\n"
        "  };\n"
        "  globalThis.Node.prototype.lookupPrefix = function(ns){\n"
        "    if (ns === undefined || ns === null || ns === '') return null;\n"
        "    const s = String(ns);\n"
        "    switch (this.nodeType) {\n"
        "      case 1: return _locatePrefix(this, s);\n"
        "      case 9: return this.documentElement ? _locatePrefix(this.documentElement, s) : null;\n"
        "      case 10: case 11: return null;\n"
        "      case 2: return this.ownerElement ? _locatePrefix(this.ownerElement, s) : null;\n"
        "      default: return this.parentElement ? _locatePrefix(this.parentElement, s) : null;\n"
        "    }\n"
        "  };\n"
        "  const _isXmlChar = cp => cp === 0x9 || cp === 0xA || cp === 0xD || (cp >= 0x20 && cp <= 0xD7FF) || (cp >= 0xE000 && cp <= 0xFFFD) || (cp >= 0x10000 && cp <= 0x10FFFF);\n"
        "  const _isValidXmlChars = s => {\n"
        "    if (s.includes('?>')) return false;\n"
        "    for (let i = 0; i < s.length; ) {\n"
        "      const cu = s.charCodeAt(i);\n"
        "      if (cu >= 0xD800 && cu <= 0xDBFF) { if (i + 1 >= s.length) return false; const lo = s.charCodeAt(i + 1); if (lo < 0xDC00 || lo > 0xDFFF) return false; i += 2; continue; }\n"
        "      if (cu >= 0xDC00 && cu <= 0xDFFF) return false;\n"
        "      if (!_isXmlChar(cu)) return false;\n"
        "      i++;\n"
        "    }\n"
        "    return true;\n"
        "  };\n"
        "  const _parsePseudoAtts = data => {\n"
        "    const s = String(data || '');\n"
        "    if (!_isValidXmlChars(s)) return new Map();\n"
        "    const map = new Map();\n"
        "    const isWS = c => c === ' ' || c === '\\t' || c === '\\r' || c === '\\n';\n"
        "    let i = 0;\n"
        "    while (i < s.length && isWS(s[i])) i++;\n"
        "    while (i < s.length) {\n"
        "      const ns = i;\n"
        "      while (i < s.length && !isWS(s[i]) && s[i] !== '=' && s[i] !== '\"' && s[i] !== \"'\") i++;\n"
        "      const name = s.slice(ns, i);\n"
        "      if (!name || !globalThis._gravityIsXmlName(name) || map.has(name)) return new Map();\n"
        "      while (i < s.length && isWS(s[i])) i++;\n"
        "      if (i >= s.length || s[i] !== '=') return new Map();\n"
        "      i++;\n"
        "      while (i < s.length && isWS(s[i])) i++;\n"
        "      if (i >= s.length || (s[i] !== '\"' && s[i] !== \"'\")) return new Map();\n"
        "      const q = s[i++]; const vs = i;\n"
        "      let val = '';\n"
        "      while (i < s.length && s[i] !== q) {\n"
        "        const ch = s[i];\n"
        "        if (ch === '<') return new Map();\n"
        "        if (ch === '&') {\n"
        "          const semi = s.indexOf(';', i + 1);\n"
        "          if (semi < 0) return new Map();\n"
        "          const ent = s.slice(i + 1, semi);\n"
        "          if (ent === 'amp') val += '&';\n"
        "          else if (ent === 'lt') val += '<';\n"
        "          else if (ent === 'gt') val += '>';\n"
        "          else if (ent === 'quot') val += '\"';\n"
        "          else if (ent === 'apos') val += \"'\";\n"
        "          else if (/^#[0-9]+$/.test(ent)) { const cp = Number(ent.slice(1)); if (!_isXmlChar(cp)) return new Map(); val += String.fromCodePoint(cp); }\n"
        "          else if (/^#x[0-9a-fA-F]+$/.test(ent)) { const cp = parseInt(ent.slice(2), 16); if (!_isXmlChar(cp)) return new Map(); val += String.fromCodePoint(cp); }\n"
        "          else return new Map();\n"
        "          i = semi + 1;\n"
        "          continue;\n"
        "        }\n"
        "        val += ch; i++;\n"
        "      }\n"
        "      if (i >= s.length || s[i] !== q) return new Map();\n"
        "      i++; map.set(name, val);\n"
        "      let ws = 0; while (i < s.length && isWS(s[i])) { ws++; i++; }\n"
        "      if (i < s.length && ws === 0) return new Map();\n"
        "    }\n"
        "    return map;\n"
        "  };\n"
        "  const _serPseudoAtts = map => Array.from(map.entries()).map(([k, v]) => k + '=\"' + v.replaceAll('&','&amp;').replaceAll('\"','&quot;').replaceAll('<','&lt;').replaceAll('>','&gt;') + '\"').join(' ');\n"
        "  const piP = globalThis.ProcessingInstruction.prototype;\n"
        "  piP.hasAttributes = function(){ return _parsePseudoAtts(this.data).size > 0; };\n"
        "  piP.getAttributeNames = function(){ return Array.from(_parsePseudoAtts(this.data).keys()); };\n"
        "  piP.getAttribute = function(n){ const v = _parsePseudoAtts(this.data).get(String(n)); return v !== undefined ? v : null; };\n"
        "  piP.hasAttribute = function(n){ return _parsePseudoAtts(this.data).has(String(n)); };\n"
        "  piP.setAttribute = function(n, v){ if(arguments.length<2) throw new TypeError(); const nm=String(n), val=String(v); if(!globalThis._gravityIsXmlName(nm)||!_isValidXmlChars(val)) throw new DOMException('Invalid PI attribute','InvalidCharacterError'); const m=_parsePseudoAtts(this.data); m.set(nm, val); this.data = _serPseudoAtts(m); };\n"
        "  piP.removeAttribute = function(n){ if(arguments.length<1) throw new TypeError(); const nm=String(n); const m=_parsePseudoAtts(this.data); if(m.delete(nm)) this.data = _serPseudoAtts(m); };\n"
        "  piP.toggleAttribute = function(n, f){ if(arguments.length<1) throw new TypeError(); const nm=String(n); if(!globalThis._gravityIsXmlName(nm)) throw new DOMException('Invalid PI attribute','InvalidCharacterError'); const m=_parsePseudoAtts(this.data); const has=m.has(nm); if(f===true){ if(!has){ m.set(nm,''); this.data=_serPseudoAtts(m); } return true; } if(f===false){ if(has){ m.delete(nm); this.data=_serPseudoAtts(m); } return false; } if(has){ m.delete(nm); this.data=_serPseudoAtts(m); return false; } m.set(nm,''); this.data=_serPseudoAtts(m); return true; };\n"
        "  class XMLHttpRequest extends globalThis.EventTarget {\n"
        "    constructor(){ super(); this.readyState=0; this.status=0; this.statusText=''; this.responseType=''; this.responseText=''; this.response=''; this.responseXML=null; this.onload=null; this.onerror=null; this.onreadystatechange=null; }\n"
        "    open(m, u, async=true){ this._m=String(m||'GET').toUpperCase(); this._u=String(u||''); this._async=(async!==false); this.readyState=1; }\n"
        "    setRequestHeader(){}\n"
        "    overrideMimeType(m){ this._mime=String(m); }\n"
        "    send(body=null){\n"
        "      let url = this._u;\n"
        "      try{ url = new URL(this._u, globalThis._gravityCurHref?globalThis._gravityCurHref():'about:blank').href; }catch(_){}\n"
        "      const complete = () => {\n"
        "        const res = globalThis._gravitySyncFetch ? globalThis._gravitySyncFetch(this._m, url, body) : null;\n"
        "        if (res && res.ok) {\n"
        "          this.status = res.status || 200; this.statusText = 'OK'; this.responseText = res.body || '';\n"
        "          const lowU = url.split('?')[0].split('#')[0].toLowerCase();\n"
        "          const mime = this._mime || (lowU.endsWith('.xhtml')?'application/xhtml+xml':(lowU.endsWith('.xml')?'application/xml':(lowU.endsWith('.svg')?'image/svg+xml':'text/html')));\n"
        "          if (this.responseType==='document'||mime==='application/xml'||mime==='application/xhtml+xml'||mime==='image/svg+xml') {\n"
        "            try{ this.responseXML = new globalThis.DOMParser().parseFromString(this.responseText, mime); }catch(_){ this.responseXML = null; }\n"
        "          }\n"
        "          this.response = (this.responseType==='document') ? this.responseXML : this.responseText;\n"
        "          this.readyState = 4;\n"
        "          const rsEv = new globalThis.Event('readystatechange'); if(typeof this.onreadystatechange==='function') this.onreadystatechange(rsEv); this.dispatchEvent(rsEv);\n"
        "          const ldEv = new globalThis.ProgressEvent('load'); if(typeof this.onload==='function') this.onload(ldEv); this.dispatchEvent(ldEv);\n"
        "        } else {\n"
        "          this.status = (res&&res.status)||0; this.readyState = 4;\n"
        "          const rsEv = new globalThis.Event('readystatechange'); if(typeof this.onreadystatechange==='function') this.onreadystatechange(rsEv); this.dispatchEvent(rsEv);\n"
        "          const erEv = new globalThis.ProgressEvent('error'); if(typeof this.onerror==='function') this.onerror(erEv); this.dispatchEvent(erEv);\n"
        "        }\n"
        "      };\n"
        "      if (this._async) globalThis.setTimeout(complete, 0); else complete();\n"
        "    }\n"
        "  }\n"
        "  globalThis.XMLHttpRequest = XMLHttpRequest;\n"
        "  cpDesc(ep, globalThis.CharacterData.prototype, ['data','length','substringData','appendData','insertData','deleteData','replaceData','before','after','replaceWith','remove','previousElementSibling','nextElementSibling']);\n"
        "  const cdDataDesc = Object.getOwnPropertyDescriptor(globalThis.CharacterData.prototype, 'data');\n"
        "  if (cdDataDesc && cdDataDesc.set) {\n"
        "    Object.defineProperty(globalThis.CharacterData.prototype, 'data', {\n"
        "      get: cdDataDesc.get,\n"
        "      set(v){ const oldLen=(this.data||'').length; const sv=(v===null?'':String(v)); cdDataDesc.set.call(this, sv); if(this.parentNode&&this.parentNode.tagName==='STYLE') globalThis._gravityStyleTextVer=(globalThis._gravityStyleTextVer||0)+1; if(globalThis._gravityOnReplaceData) globalThis._gravityOnReplaceData(this, 0, oldLen, sv.length); },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  const nodeNvDesc = Object.getOwnPropertyDescriptor(globalThis.Node.prototype, 'nodeValue');\n"
        "  if (nodeNvDesc && nodeNvDesc.set) {\n"
        "    Object.defineProperty(globalThis.Node.prototype, 'nodeValue', {\n"
        "      get: nodeNvDesc.get,\n"
        "      set(v){ const nt=this.nodeType; if(nt===3||nt===4||nt===7||nt===8){ const oldLen=(this.data||'').length; const sv=(v===null?'':String(v)); nodeNvDesc.set.call(this, sv); if(this.parentNode&&this.parentNode.tagName==='STYLE') globalThis._gravityStyleTextVer=(globalThis._gravityStyleTextVer||0)+1; if(globalThis._gravityOnReplaceData) globalThis._gravityOnReplaceData(this, 0, oldLen, sv.length); } else { nodeNvDesc.set.call(this, v); } },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  globalThis._gravityStyleTextVer = 0;\n"
        "  const nodeTcDesc = Object.getOwnPropertyDescriptor(globalThis.Node.prototype, 'textContent') || Object.getOwnPropertyDescriptor(ep, 'textContent');\n"
        "  if (nodeTcDesc && nodeTcDesc.set) {\n"
        "    const _tcWrap = {\n"
        "      get: nodeTcDesc.get,\n"
        "      set(v){ const nt=this.nodeType; if(nt===3||nt===4||nt===7||nt===8){ const oldLen=(this.data||'').length; const sv=(v===null?'':String(v)); nodeTcDesc.set.call(this, sv); if(this.parentNode&&this.parentNode.tagName==='STYLE') globalThis._gravityStyleTextVer++; if(globalThis._gravityOnReplaceData) globalThis._gravityOnReplaceData(this, 0, oldLen, sv.length); } else { nodeTcDesc.set.call(this, v); if(nt===1&&this.tagName==='STYLE') globalThis._gravityStyleTextVer++; } },\n"
        "      configurable: true\n"
        "    };\n"
        "    Object.defineProperty(globalThis.Node.prototype, 'textContent', _tcWrap);\n"
        "    Object.defineProperty(ep, 'textContent', _tcWrap);\n"
        "  }\n"
        "  for (const _cm of ['appendData','insertData','deleteData','replaceData']) { const _co = globalThis.CharacterData.prototype[_cm]; if (typeof _co === 'function') globalThis.CharacterData.prototype[_cm] = function(){ const r = _co.apply(this, arguments); if (this.parentNode && this.parentNode.tagName === 'STYLE') globalThis._gravityStyleTextVer = (globalThis._gravityStyleTextVer || 0) + 1; return r; }; }\n"
        "  cpDesc(ep, globalThis.Text.prototype, ['splitText','wholeText']);\n"
        "  cpDesc(ep, globalThis.DocumentType.prototype, ['name','publicId','systemId','before','after','replaceWith','remove']);\n"
        "  cpDesc(ep, globalThis.ProcessingInstruction.prototype, ['target']);\n"
        "  cpDesc(ep, globalThis.DocumentFragment.prototype, ['children','firstElementChild','lastElementChild','childElementCount','querySelector','querySelectorAll','getElementById','append','prepend','replaceChildren','moveBefore']);\n"
        "  globalThis.ShadowRoot = class ShadowRoot extends globalThis.DocumentFragment {};\n"
        "  cpDesc(ep, globalThis.ShadowRoot.prototype, ['innerHTML','host','mode']);\n"
        "  Object.defineProperty(globalThis.ShadowRoot.prototype, 'slotAssignment', { get(){ return (globalThis._gravityShadowIsManual && globalThis._gravityShadowIsManual(this)) ? 'manual' : 'named'; }, configurable: true });\n"
        "  const _srAdoptedWm = new WeakMap();\n"
        "  globalThis.ShadowRoot.prototype._syncAdoptedSheets = function(){ const arr=_srAdoptedWm.get(this)||[]; if(globalThis._gravitySyncAdoptedSheets) globalThis._gravitySyncAdoptedSheets(this, arr.map(s=>s._cssText||'')); };\n"
        "  Object.defineProperty(globalThis.ShadowRoot.prototype, 'adoptedStyleSheets', { get(){ if(!_srAdoptedWm.has(this)) _srAdoptedWm.set(this,[]); return _srAdoptedWm.get(this); }, set(arr){ if(!Array.isArray(arr)) throw new TypeError(); const prev=_srAdoptedWm.get(this)||[]; for(const s of prev) if(s&&s._owners) s._owners.delete(this); const next=arr.slice(); _srAdoptedWm.set(this,next); for(const s of next) if(s&&s._owners) s._owners.add(this); this._syncAdoptedSheets(); }, configurable: true });\n"
        "  const _elCeReg = new WeakMap();\n"
        "  class CustomElementRegistry {\n"
        "    constructor(){ this._isGlobal = false; this._defs = new Map(); this._waiters = new Map(); }\n"
        "    define(name, ctor, opts){\n"
        "      const n = String(name||'').toLowerCase();\n"
        "      if(this._isGlobal) return this._hostRef.define(n, ctor, opts);\n"
        "      if(this._defs.has(n)) throw new DOMException('NotSupportedError','NotSupportedError');\n"
        "      this._defs.set(n, ctor);\n"
        "      const ws = this._waiters.get(n); if(ws){ this._waiters.delete(n); for(const fn of ws) fn(ctor); }\n"
        "    }\n"
        "    get(name){ const n = String(name||'').toLowerCase(); return this._isGlobal ? this._hostRef.get(n) : this._defs.get(n); }\n"
        "    whenDefined(name){\n"
        "      const n = String(name||'').toLowerCase();\n"
        "      if(this._isGlobal) return this._hostRef.whenDefined(n);\n"
        "      if(this._defs.has(n)) return Promise.resolve(this._defs.get(n));\n"
        "      return new Promise(res => { if(!this._waiters.has(n)) this._waiters.set(n, []); this._waiters.get(n).push(res); });\n"
        "    }\n"
        "    upgrade(root){ if(this._isGlobal && this._hostRef && this._hostRef.upgrade) this._hostRef.upgrade(root); }\n"
        "  }\n"
        "  if (globalThis.customElements) {\n"
        "    const _gCeHost = globalThis.customElements;\n"
        "    const _gCe = Object.create(CustomElementRegistry.prototype);\n"
        "    _gCe._isGlobal = true; _gCe._defs = new Map(); _gCe._waiters = new Map(); _gCe._hostRef = _gCeHost;\n"
        "    globalThis.customElements = _gCe;\n"
        "  }\n"
        "  globalThis.CustomElementRegistry = CustomElementRegistry;\n"
        "  Object.defineProperty(ep, 'customElementRegistry', { get(){ return _elCeReg.has(this) ? _elCeReg.get(this) : ((this.ownerDocument && this.ownerDocument._customReg) || globalThis.customElements || null); }, configurable: true });\n"
        "  Object.defineProperty(globalThis.ShadowRoot.prototype, 'customElementRegistry', { get(){ return _elCeReg.has(this) ? _elCeReg.get(this) : globalThis.customElements; }, configurable: true });\n"
        "  const _origAttachShadow = ep.attachShadow;\n"
        "  if (_origAttachShadow) {\n"
        "    ep.attachShadow = function(init){\n"
        "      const sr = _origAttachShadow.call(this, init);\n"
        "      if (sr && init && init.customElementRegistry !== undefined) _elCeReg.set(sr, init.customElementRegistry);\n"
        "      return sr;\n"
        "    };\n"
        "  }\n"
        "  const _wrapDocCreateEl = d => {\n"
        "    const origCE = d.createElement;\n"
        "    if (!origCE) return;\n"
        "    d.createElement = function(tag, opts){\n"
        "      const el = origCE.call(this, tag, opts);\n"
        "      if (el && opts && typeof opts === 'object' && 'customElementRegistry' in opts && opts.customElementRegistry !== undefined) {\n"
        "        _elCeReg.set(el, opts.customElementRegistry);\n"
        "      }\n"
        "      return el;\n"
        "    };\n"
        "  };\n"
        "  _wrapDocCreateEl(document); _wrapDocCreateEl(ddProto);\n"
        "  const _origElMatches = ep.matches;\n"
        "  if (_origElMatches) {\n"
        "    ep.matches = function(sel){\n"
        "      if (String(sel).trim() === ':defined' && this.localName && this.localName.includes('-')) {\n"
        "        const reg = this.customElementRegistry;\n"
        "        if (reg && !reg._isGlobal) return !!reg.get(this.localName);\n"
        "      }\n"
        "      return _origElMatches.call(this, sel);\n"
        "    };\n"
        "    ep.webkitMatchesSelector = ep.matches;\n"
        "  }\n"
        "  Object.defineProperty(globalThis.ShadowRoot.prototype, 'activeElement', { get(){ let c=globalThis._gravityRawActiveElement?globalThis._gravityRawActiveElement():document.activeElement; while(c){ const r=c.getRootNode?c.getRootNode():null; if(r===this) return c; if(r&&r.host){ c=r.host; continue; } break; } return null; }, configurable: true });\n"
        "  const _hitInRect = (r, x, y) => r && x >= r[0] && x <= r[0] + r[2] && y >= r[1] && y <= r[1] + r[3];\n"
        "  const _elemFromPoint = (root, x, y) => {\n"
        "    if (!root || !Number.isFinite(x) || !Number.isFinite(y)) return null;\n"
        "    let best = null;\n"
        "    if (root === globalThis.document && globalThis._gravityHitTest) {\n"
        "      best = globalThis._gravityHitTest(x, y);\n"
        "      while (best && best.getRootNode) {\n"
        "        const rn = best.getRootNode();\n"
        "        if (rn === root || !rn || !rn.host) break;\n"
        "        best = rn.host;\n"
        "      }\n"
        "    } else if (root.querySelectorAll) {\n"
        "      const all = Array.from(root.querySelectorAll('*'));\n"
        "      for (const el of all) {\n"
        "        const rect = globalThis._gravityNodeRect ? globalThis._gravityNodeRect(el) : null;\n"
        "        if (_hitInRect(rect, x, y)) best = el;\n"
        "      }\n"
        "    }\n"
        "    if (best && best.localName === 'img' && root.querySelectorAll) {\n"
        "      const um = best.getAttributeNS(null, 'usemap');\n"
        "      if (um && um.startsWith('#')) {\n"
        "        const mnm = um.slice(1);\n"
        "        for (const mp of root.querySelectorAll('map')) {\n"
        "          if (mp.getAttributeNS(null, 'name') === mnm || mp.getAttributeNS(null, 'id') === mnm) {\n"
        "            const imgR = globalThis._gravityNodeRect(best);\n"
        "            for (const ar of mp.querySelectorAll('area')) {\n"
        "              const cs = String(ar.getAttributeNS(null, 'coords') || '').split(',').map(Number);\n"
        "              const sh = String(ar.getAttributeNS(null, 'shape') || 'rect').toLowerCase();\n"
        "              if (sh === 'default' || (sh === 'rect' && cs.length >= 4 && x >= imgR[0] + cs[0] && x <= imgR[0] + cs[2] && y >= imgR[1] + cs[1] && y <= imgR[1] + cs[3])) return ar;\n"
        "            }\n"
        "            break;\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return best;\n"
        "  };\n"
        "  document.elementFromPoint = function(x, y){ return _elemFromPoint(this, Number(x), Number(y)); };\n"
        "  ddProto.elementFromPoint = document.elementFromPoint;\n"
        "  globalThis.ShadowRoot.prototype.elementFromPoint = function(x, y){ return _elemFromPoint(this, Number(x), Number(y)); };\n"
        "  for (const pk of ['target','data','length','wholeText','name','publicId','systemId','host','mode']) delete ep[pk];\n"
        "  const _linkUrlProp = part => ({ get(){ try { const u = new URL(this.getAttribute('href')||'', globalThis._gravityCurHref?globalThis._gravityCurHref():'https://wpt.test/'); return u[part]||''; } catch(_) { return ''; } }, set(v){ try { const base = globalThis._gravityCurHref?globalThis._gravityCurHref():'https://wpt.test/'; const u = new URL(this.getAttribute('href')||base, base); const s = String(v); if(part==='pathname'){ const p = s.startsWith('/') ? s : ('/'+s); const n = new URL(u.protocol+'//'+u.host+p+u.search+u.hash); this.setAttribute('href', n.href); } else { u[part] = s; this.setAttribute('href', u.href); } } catch(_) {} }, configurable: true });\n"
        "  for (const ap of [globalThis.HTMLAnchorElement && globalThis.HTMLAnchorElement.prototype, globalThis.HTMLAreaElement && globalThis.HTMLAreaElement.prototype]) {\n"
        "    if (ap) for (const part of ['protocol','host','hostname','port','pathname','search','hash','origin']) Object.defineProperty(ap, part, _linkUrlProp(part));\n"
        "  }\n"
        "  (function(){\n"
        "    const BEZIER_EPS = 1e-7, BEZIER_BISECT = 24, MS_PER_SEC = 1000;\n"
        "    const NONNEG_PROPS = new Set(['flex-grow','flex-shrink','flex-basis','width','height','min-width','max-width','min-height','max-height','padding-top','padding-right','padding-bottom','padding-left','row-gap','column-gap','font-size','border-top-width','border-right-width','border-bottom-width','border-left-width','border-spacing','fit-tolerance']);\n"
        "    const INITIAL_VAL = { 'grid-template-areas':'none','flex-grow':'0','flex-shrink':'1','flex-basis':'auto','order':'0','opacity':'1','z-index':'auto','row-gap':'0px','column-gap':'0px','border-spacing':'0px 0px','padding-top':'0px','padding-right':'0px','padding-bottom':'0px','padding-left':'0px','margin-top':'0px','margin-right':'0px','margin-bottom':'0px','margin-left':'0px' };\n"
        "    const INHERITED_PROPS = new Set(['border-spacing','border-collapse','caption-side','empty-cells','color','cursor','direction','font-family','font-size','font-style','font-variant','font-weight','letter-spacing','line-height','list-style-type','quotes','text-align','text-indent','text-transform','visibility','white-space','word-spacing','writing-mode']);\n"
        "    const INT_PROPS = new Set(['order','z-index']);\n"
        "    const NAMED_COLORS = { transparent:[0,0,0,0], black:[0,0,0,1], white:[255,255,255,1], red:[255,0,0,1], lime:[0,255,0,1], blue:[0,0,255,1], green:[0,128,0,1], yellow:[255,255,0,1], orange:[255,165,0,1], purple:[128,0,128,1], rebeccapurple:[102,51,153,1], gray:[128,128,128,1], grey:[128,128,128,1] };\n"
        "    const toKebab = k => { let s=String(k); if(s==='cssOffset') return 'offset'; if(s==='cssFloat') return 'float'; return s.startsWith('--')?s:s.replace(/[A-Z]/g,m=>'-'+m.toLowerCase()); };\n"
        "    const parseTimeMs = s => { const m=String(s||'').trim().match(/^(-?\\d*\\.?\\d+)(ms|s)$/i); return m ? parseFloat(m[1])*(m[2].toLowerCase()==='s'?MS_PER_SEC:1) : 0; };\n"
        "    const evalCubicBezier = (x1, y1, x2, y2, x) => {\n"
        "      const cx = 3*x1, bx = 3*(x2 - x1) - cx, ax = 1 - cx - bx;\n"
        "      const cy = 3*y1, by = 3*(y2 - y1) - cy, ay = 1 - cy - by;\n"
        "      const sx = t => ((ax*t + bx)*t + cx)*t;\n"
        "      const sy = t => ((ay*t + by)*t + cy)*t;\n"
        "      const dx = t => (3*ax*t + 2*bx)*t + cx;\n"
        "      let lo = 0, hi = 1, t = Math.max(0, Math.min(1, x));\n"
        "      for (let i = 0; i < 8; i++) { const err = sx(t) - x; if (Math.abs(err) < BEZIER_EPS) return sy(t); const d = dx(t); if (Math.abs(d) < BEZIER_EPS) break; t -= err / d; }\n"
        "      t = 0.5*(lo + hi);\n"
        "      for (let i = 0; i < BEZIER_BISECT; i++) { const v = sx(t); if (Math.abs(v - x) < BEZIER_EPS) break; if (x > v) lo = t; else hi = t; t = 0.5*(lo + hi); }\n"
        "      return sy(t);\n"
        "    };\n"
        "    const evalEasing = (fn, p) => {\n"
        "      const s = String(fn || 'ease').trim().toLowerCase();\n"
        "      if (s === 'linear') return p;\n"
        "      if (s === 'step-start') return 1;\n"
        "      if (s === 'step-end') return p >= 1 ? 1 : 0;\n"
        "      if (s === 'ease') return evalCubicBezier(0.25, 0.1, 0.25, 1.0, p);\n"
        "      if (s === 'ease-in') return evalCubicBezier(0.42, 0.0, 1.0, 1.0, p);\n"
        "      if (s === 'ease-out') return evalCubicBezier(0.0, 0.0, 0.58, 1.0, p);\n"
        "      if (s === 'ease-in-out') return evalCubicBezier(0.42, 0.0, 0.58, 1.0, p);\n"
        "      let m = s.match(/^cubic-bezier\\(([^)]+)\\)$/);\n"
        "      if (m) { const a = m[1].split(',').map(Number); if (a.length === 4 && a.every(isFinite)) return evalCubicBezier(a[0], a[1], a[2], a[3], p); }\n"
        "      m = s.match(/^steps\\(\\s*(\\d+)\\s*(?:,\\s*([a-z-]+))?\\s*\\)$/);\n"
        "      if (m) { const n = Math.max(1, parseInt(m[1], 10)); const jt = m[2] || 'end'; const step = (jt === 'start' || jt === 'jump-start') ? ((p <= 0 ? 1 : Math.min(n, Math.floor(p*n) + 1)) / n) : (Math.floor(p*n) / n); return Math.max(0, Math.min(1, step)); }\n"
        "      return p;\n"
        "    };\n"
        "    const parseColorVal = v => { const s=String(v).trim().toLowerCase(); if(NAMED_COLORS[s]) return NAMED_COLORS[s]; let m=s.match(/^rgb\\(([^)]+)\\)$/); if(m){ const p=m[1].split(',').map(Number); return [p[0],p[1],p[2],1]; } m=s.match(/^rgba\\(([^)]+)\\)$/); if(m){ const p=m[1].split(',').map(Number); return p; } return null; };\n"
        "    const CSS_INF_CLAMP = 1e7;\n"
        "    const _isInfCalc = v => /^calc\\(\\s*(?:(-?)infinity\\s*\\*\\s*([\\d.]+px)|([\\d.]+px)\\s*\\*\\s*(-?)infinity)\\s*\\)$/i.test(String(v||'').trim());\n"
        "    const _infSign = v => { const m = String(v||'').trim().match(/^calc\\(\\s*(?:(-?)infinity\\s*\\*|[^*]+\\*\\s*(-?)infinity)/i); return m ? ((m[1]==='-'||m[2]==='-')?-1:1) : 0; };\n"
        "    const parseDimVal = v => { const s=String(v).trim(); if(s==='0') return {num:0, unit:''}; const m=s.match(/^(-?\\d*\\.?\\d+(?:e[+-]?\\d+)?)(px|%|em|rem|fr|deg|rad|grad|turn)?$/i); return m ? { num: parseFloat(m[1]), unit: (m[2]||'').toLowerCase() } : null; };\n"
        "    const fmtNum = v => { const r = Math.round(v*10000)/10000; return String(Object.is(r, -0) ? 0 : r); };\n"
        "    const parseCalcLin = v => {\n"
        "      const d = parseDimVal(v);\n"
        "      if (d) {\n"
        "        if (d.unit === '' && d.num === 0) return { px: 0, pct: 0 };\n"
        "        if (d.unit === 'px') return { px: d.num, pct: 0 };\n"
        "        if (d.unit === '%') return { px: 0, pct: d.num };\n"
        "        return null;\n"
        "      }\n"
        "      const m = String(v).trim().match(/^calc\\(\\s*([^\\s+-]+)\\s*([+-])\\s*([^\\s)]+)\\s*\\)$/i);\n"
        "      if (!m) return null;\n"
        "      const a = parseDimVal(m[1]), b = parseDimVal(m[3]);\n"
        "      if (!a || !b) return null;\n"
        "      const sb = m[2] === '-' ? -1 : 1;\n"
        "      let px = 0, pct = 0;\n"
        "      for (const [x, sg] of [[a, 1], [b, sb]]) {\n"
        "        if (x.unit === 'px') px += sg * x.num;\n"
        "        else if (x.unit === '%') pct += sg * x.num;\n"
        "        else if (x.num !== 0) return null;\n"
        "      }\n"
        "      return { px, pct };\n"
        "    };\n"
        "    const fmtCalcLin = (px, pct, nn, zeroUnit) => {\n"
        "      const hasPx = Math.abs(px) > 1e-6, hasPct = Math.abs(pct) > 1e-6;\n"
        "      if (nn && !(hasPx && hasPct)) { px = Math.max(0, px); pct = Math.max(0, pct); }\n"
        "      const fPx = Math.abs(px) > 1e-6, fPct = Math.abs(pct) > 1e-6;\n"
        "      if (!fPx && !fPct) return '0' + (zeroUnit || 'px');\n"
        "      if (!fPct) return fmtNum(px) + 'px';\n"
        "      if (!fPx) return fmtNum(pct) + '%';\n"
        "      const apx = Math.abs(px);\n"
        "      return px >= 0 ? `calc(${fmtNum(pct)}% + ${fmtNum(apx)}px)` : `calc(${fmtNum(pct)}% - ${fmtNum(apx)}px)`;\n"
        "    };\n"
        "    const normKfVal = (prop, v) => { const s=String(v).trim().toLowerCase(); return ((s==='initial'||(s==='unset'&&!INHERITED_PROPS.has(prop))) && INITIAL_VAL[prop]!==undefined) ? INITIAL_VAL[prop] : v; };\n"
        "    const _parseTrackList = s => {\n"
        "      const str = String(s || '').trim(); if (!str || str === 'none') return null;\n"
        "      const toks = []; let i = 0;\n"
        "      while (i < str.length) {\n"
        "        while (i < str.length && /\\s/.test(str[i])) i++; if (i >= str.length) break;\n"
        "        if (str[i] === '[') { const j = str.indexOf(']', i); if (j < 0) return null; toks.push({ k: 'name', v: str.slice(i, j+1) }); i = j+1; continue; }\n"
        "        let start = i, d = 0;\n"
        "        while (i < str.length && (d > 0 || !/[\\s\\[]/.test(str[i]))) { if (str[i]==='(') d++; else if (str[i]===')' && d>0) d--; i++; }\n"
        "        if (d !== 0 || i === start) return null;\n"
        "        toks.push({ k: 'sz', v: str.slice(start, i) });\n"
        "      }\n"
        "      const tracks = []; let lead = ''; const structParts = [];\n"
        "      for (const tk of toks) {\n"
        "        if (tk.k === 'name') { if (tracks.length === 0) lead = (lead ? lead+' ' : '') + tk.v; else tracks[tracks.length-1].after = (tracks[tracks.length-1].after ? tracks[tracks.length-1].after+' ' : '') + tk.v; }\n"
        "        else {\n"
        "          const rp = _splitFn2(tk.v, 'repeat');\n"
        "          if (rp && rp.length === 2 && /^\\d+$/.test(rp[0])) {\n"
        "            const cnt = Math.min(256, parseInt(rp[0], 10));\n"
        "            const sub = cnt > 0 ? _parseTrackList(rp[1]) : null;\n"
        "            if (!sub) return null;\n"
        "            structParts.push('r' + cnt + ':' + sub.tracks.length);\n"
        "            tracks.push({ sz: tk.v, after: '' });\n"
        "          } else if (rp) {\n"
        "            return null;\n"
        "          } else {\n"
        "            structParts.push('t');\n"
        "            tracks.push({ sz: tk.v, after: '' });\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "      return tracks.length > 0 ? { lead, tracks, struct: structParts.join(',') } : null;\n"
        "    };\n"
        "    const _fmtTrackList = tl => {\n"
        "      const parts = []; if (tl.lead) parts.push(tl.lead);\n"
        "      for (let i=0;i<tl.tracks.length;i++) { parts.push(tl.tracks[i].sz); if (tl.tracks[i].after) parts.push(tl.tracks[i].after); }\n"
        "      return parts.join(' ');\n"
        "    };\n"
        "    const _canInterpTrackLists = (a, b) => {\n"
        "      const ta = _parseTrackList(a), tb = _parseTrackList(b);\n"
        "      if (!ta || !tb || ta.tracks.length !== tb.tracks.length) return false;\n"
        "      if (ta.struct !== tb.struct) return false;\n"
        "      return true;\n"
        "    };\n"
        "    const _splitFn2 = (s, fn) => {\n"
        "      const st = String(s||'').trim(); const low = st.toLowerCase();\n"
        "      if (!low.startsWith(fn+'(') || !st.endsWith(')')) return null;\n"
        "      const inner = st.slice(fn.length+1, -1); let d = 0, cm = -1;\n"
        "      for (let i=0;i<inner.length;i++){ if(inner[i]==='(') d++; else if(inner[i]===')'&&d>0) d--; else if(inner[i]===','&&d===0){ cm=i; break; } }\n"
        "      return cm > 0 ? [inner.slice(0,cm).trim(), inner.slice(cm+1).trim()] : [inner.trim()];\n"
        "    };\n"
        "    const _isGridTrackProp = pr => pr === 'grid-template-columns' || pr === 'grid-template-rows';\n"
        "    const _parseRepeatFn = s => {\n"
        "      const sp = _splitFn2(s, 'repeat');\n"
        "      if (!sp || sp.length !== 2) return null;\n"
        "      const cnt = sp[0];\n"
        "      if (!/^\\d+$/.test(cnt)) return null;\n"
        "      const tl = _parseTrackList(sp[1]);\n"
        "      return tl ? { count: cnt, list: tl } : null;\n"
        "    };\n"
        "    const _interpTrackBreadth = (a, b, p) => {\n"
        "      const ra = _parseRepeatFn(a), rb = _parseRepeatFn(b);\n"
        "      if (ra && rb && ra.count === rb.count && ra.list.tracks.length === rb.list.tracks.length) {\n"
        "        const names = p < 0.5 ? ra.list : rb.list;\n"
        "        const parts = []; if (names.lead) parts.push(names.lead);\n"
        "        for (let i=0;i<ra.list.tracks.length;i++){\n"
        "          const rs = _interpTrackBreadth(ra.list.tracks[i].sz, rb.list.tracks[i].sz, p);\n"
        "          parts.push(rs !== null ? rs : (p < 0.5 ? ra.list.tracks[i].sz : rb.list.tracks[i].sz));\n"
        "          if (names.tracks[i].after) parts.push(names.tracks[i].after);\n"
        "        }\n"
        "        return `repeat(${ra.count}, ${parts.join(' ')})`;\n"
        "      }\n"
        "      const da = parseDimVal(a), db = parseDimVal(b);\n"
        "      if (da && db) {\n"
        "        if (da.unit === db.unit) { let v = da.num + p*(db.num - da.num); if (da.unit==='fr'||da.unit==='px'||da.unit==='%') v = Math.max(0, v); return fmtNum(v) + da.unit; }\n"
        "        const la = parseCalcLin(a), lb = parseCalcLin(b);\n"
        "        if (la && lb) {\n"
        "          const px = la.px + p*(lb.px - la.px), pct = la.pct + p*(lb.pct - la.pct);\n"
        "          const hasPctEnd = (da.unit === '%' || db.unit === '%');\n"
        "          if (hasPctEnd && Math.abs(pct) < 1e-6) return `calc(0% + ${fmtNum(Math.max(0, px))}px)`;\n"
        "          return fmtCalcLin(px, pct, true, '%');\n"
        "        }\n"
        "      }\n"
        "      const la = parseCalcLin(a), lb = parseCalcLin(b);\n"
        "      if (la && lb) {\n"
        "        const px = la.px + p*(lb.px - la.px), pct = la.pct + p*(lb.pct - la.pct);\n"
        "        const hasPctEnd = (String(a).indexOf('%') >= 0 || String(b).indexOf('%') >= 0);\n"
        "        if (hasPctEnd && Math.abs(pct) < 1e-6) return `calc(0% + ${fmtNum(Math.max(0, px))}px)`;\n"
        "        return fmtCalcLin(px, pct, true, '%');\n"
        "      }\n"
        "      const ma = _splitFn2(a, 'minmax'), mb = _splitFn2(b, 'minmax');\n"
        "      if (ma && mb && ma.length === 2 && mb.length === 2) {\n"
        "        const r0 = _interpTrackBreadth(ma[0], mb[0], p), r1 = _interpTrackBreadth(ma[1], mb[1], p);\n"
        "        const o0 = r0 !== null ? r0 : (p < 0.5 ? ma[0] : mb[0]);\n"
        "        const o1 = r1 !== null ? r1 : (p < 0.5 ? ma[1] : mb[1]);\n"
        "        return `minmax(${o0}, ${o1})`;\n"
        "      }\n"
        "      const fa = _splitFn2(a, 'fit-content'), fb = _splitFn2(b, 'fit-content');\n"
        "      if (fa && fb && fa.length === 1 && fb.length === 1) {\n"
        "        const r0 = _interpTrackBreadth(fa[0], fb[0], p);\n"
        "        if (r0 !== null) return `fit-content(${r0})`;\n"
        "      }\n"
        "      return a === b ? a : null;\n"
        "    };\n"
        "    const _composeTrackBreadth = (a, b) => {\n"
        "      const ra = _parseRepeatFn(a), rb = _parseRepeatFn(b);\n"
        "      if (ra && rb && ra.count === rb.count && ra.list.tracks.length === rb.list.tracks.length) {\n"
        "        const parts = []; if (ra.list.lead) parts.push(ra.list.lead);\n"
        "        for (let i=0;i<ra.list.tracks.length;i++) {\n"
        "          parts.push(_composeTrackBreadth(ra.list.tracks[i].sz, rb.list.tracks[i].sz));\n"
        "          if (ra.list.tracks[i].after) parts.push(ra.list.tracks[i].after);\n"
        "        }\n"
        "        return `repeat(${ra.count}, ${parts.join(' ')})`;\n"
        "      }\n"
        "      const la = parseCalcLin(a), lb = parseCalcLin(b);\n"
        "      if (la && lb) {\n"
        "        const px = la.px + lb.px, pct = la.pct + lb.pct;\n"
        "        if (Math.abs(pct) > 1e-6 && Math.abs(px) > 1e-6) return fmtCalcLin(px, pct, false, '%');\n"
        "        return Math.abs(pct) > 1e-6 ? `${fmtNum(pct)}%` : `${fmtNum(px)}px`;\n"
        "      }\n"
        "      const da = parseDimVal(a), db = parseDimVal(b);\n"
        "      if (da && db && da.unit === db.unit) return fmtNum(da.num + db.num) + da.unit;\n"
        "      const ma = _splitFn2(a, 'minmax'), mb = _splitFn2(b, 'minmax');\n"
        "      if (ma && mb && ma.length === 2 && mb.length === 2) {\n"
        "        const r0 = _composeTrackBreadth(ma[0], mb[0]), r1 = _composeTrackBreadth(ma[1], mb[1]);\n"
        "        return `minmax(${r0}, ${r1})`;\n"
        "      }\n"
        "      const fa = _splitFn2(a, 'fit-content'), fb = _splitFn2(b, 'fit-content');\n"
        "      if (fa && fb && fa.length === 1 && fb.length === 1) {\n"
        "        return `fit-content(${_composeTrackBreadth(fa[0], fb[0])})`;\n"
        "      }\n"
        "      return b;\n"
        "    };\n"
        "    const interpVal = (prop, fromStr, toStr, p) => {\n"
        "      fromStr = normKfVal(prop, fromStr); toStr = normKfVal(prop, toStr);\n"
        "      if (fromStr === toStr) {\n"
        "        if (prop === 'border-spacing') { const sp = String(fromStr).trim().split(/\\s+/); if (sp.length === 2 && sp[0] === sp[1]) return sp[0]; }\n"
        "        return fromStr;\n"
        "      }\n"
        "      if (prop === 'grid-template-columns' || prop === 'grid-template-rows') {\n"
        "        const ta = _parseTrackList(fromStr), tb = _parseTrackList(toStr);\n"
        "        if (ta && tb && ta.tracks.length === tb.tracks.length && ta.struct === tb.struct) {\n"
        "          const names = p < 0.5 ? ta : tb;\n"
        "          const parts = []; if (names.lead) parts.push(names.lead);\n"
        "          for (let i=0;i<ta.tracks.length;i++){\n"
        "            const rs = _interpTrackBreadth(ta.tracks[i].sz, tb.tracks[i].sz, p);\n"
        "            parts.push(rs !== null ? rs : (p < 0.5 ? ta.tracks[i].sz : tb.tracks[i].sz));\n"
        "            if (names.tracks[i].after) parts.push(names.tracks[i].after);\n"
        "          }\n"
        "          return parts.join(' ');\n"
        "        }\n"
        "        const pick = p < 0.5 ? (ta ? _fmtTrackList(ta) : fromStr) : (tb ? _fmtTrackList(tb) : toStr);\n"
        "        return pick;\n"
        "      }\n";
    static constexpr std::string_view kBootDomTraversalPart1bJs =
        "      const c0 = parseColorVal(fromStr), c1 = parseColorVal(toStr);\n"
        "      if (c0 && c1) {\n"
        "        const a = Math.max(0, Math.min(1, c0[3] + p*(c1[3]-c0[3]))); const r = Math.max(0, Math.min(255, Math.round(c0[0] + p*(c1[0]-c0[0])))); const g = Math.max(0, Math.min(255, Math.round(c0[1] + p*(c1[1]-c0[1])))); const b = Math.max(0, Math.min(255, Math.round(c0[2] + p*(c1[2]-c0[2]))));\n"
        "        return a >= 1 ? `rgb(${r}, ${g}, ${b})` : `rgba(${r}, ${g}, ${b}, ${fmtNum(a)})`;\n"
        "      }\n"
        "      if (prop === 'font-style') {\n"
        "        const ob0 = String(fromStr).trim().match(/^oblique(?:\\s+(-?\\d*\\.?\\d+)deg)?$/i), ob1 = String(toStr).trim().match(/^oblique(?:\\s+(-?\\d*\\.?\\d+)deg)?$/i);\n"
        "        if (ob0 && ob1) { const a0 = ob0[1] !== undefined ? parseFloat(ob0[1]) : 14, a1 = ob1[1] !== undefined ? parseFloat(ob1[1]) : 14; return 'oblique ' + fmtNum(Math.max(-90, Math.min(90, a0 + p*(a1-a0)))) + 'deg'; }\n"
        "      }\n"
        "      if (prop === 'font-variation-settings') {\n"
        "        const parseFvs = s => { const out=[]; for (const part of String(s||'').split(',')) { const m=part.trim().match(/^['\"]([^'\"]{4})['\"]\\s+(-?\\d*\\.?\\d+(?:e[+-]?\\d+)?)$/i); if(!m) return null; out.push([m[1], parseFloat(m[2])]); } return out.length?out:null; };\n"
        "        const f0 = parseFvs(fromStr), f1 = parseFvs(toStr);\n"
        "        if (f0 && f1 && f0.length === f1.length && f0.every((x,i) => x[0] === f1[i][0])) {\n"
        "          return f0.map((x,i) => '\"' + x[0] + '\" ' + fmtNum(x[1] + p*(f1[i][1] - x[1]))).join(', ');\n"
        "        }\n"
        "      }\n"
        "      if (prop === 'font-palette') {\n"
        "        const normPal = s => {\n"
        "          const m = String(s||'').trim().match(/^palette-mix\\(\\s*in\\s+([a-z0-9-]+)\\s*,\\s*([^,\\s]+)\\s+(-?\\d*\\.?\\d+(?:e[+-]?\\d+)?)%\\s*,\\s*([^,\\s)]+)\\s*\\)$/i);\n"
        "          if (!m) return String(s||'').trim();\n"
        "          const w1 = parseFloat(m[3]); return 'palette-mix(in ' + m[1].toLowerCase() + ', ' + m[2] + ' ' + fmtNum(w1) + '%, ' + m[4] + ' ' + fmtNum(100 - w1) + '%)';\n"
        "        };\n"
        "        const p0 = normPal(fromStr), p1 = normPal(toStr);\n"
        "        if (p0 && p1 && p0 !== p1) {\n"
        "          if (p <= 0) return p0;\n"
        "          if (p >= 1) return p1;\n"
        "          if (Math.abs(p - 0.5) < 1e-6) return 'palette-mix(in oklab, ' + p0 + ', ' + p1 + ')';\n"
        "          return 'palette-mix(in oklab, ' + p0 + ' ' + fmtNum((1 - p) * 100) + '%, ' + p1 + ' ' + fmtNum(p * 100) + '%)';\n"
        "        }\n"
        "      }\n"
        "      if (prop === 'border-spacing') {\n"
        "        const fp = String(fromStr).trim().split(/\\s+/), tp = String(toStr).trim().split(/\\s+/);\n"
        "        if (fp.length >= 1 && tp.length >= 1 && (fp.length === 2 || tp.length === 2)) {\n"
        "          const fx = fp[0], fy = fp[1] || fp[0], tx = tp[0], ty = tp[1] || tp[0];\n"
        "          const d0x = parseDimVal(fx), d1x = parseDimVal(tx), d0y = parseDimVal(fy), d1y = parseDimVal(ty);\n"
        "          if (d0x && d1x && d0y && d1y) {\n"
        "            const interpPart = (a, b) => { let v = a.num + p*(b.num - a.num); v = Math.max(0, v); return fmtNum(v) + (a.unit || b.unit || 'px'); };\n"
        "            const rx = interpPart(d0x, d1x), ry = interpPart(d0y, d1y);\n"
        "            return (rx === ry) ? rx : (rx + ' ' + ry);\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "      if (_isInfCalc(fromStr) || _isInfCalc(toStr)) {\n"
        "        const s0 = _isInfCalc(fromStr) ? _infSign(fromStr) : 0, s1 = _isInfCalc(toStr) ? _infSign(toStr) : 0;\n"
        "        const v = (1 - p) * (s0 ? s0 * Infinity : (parseDimVal(fromStr)?.num || 0)) + p * (s1 ? s1 * Infinity : (parseDimVal(toStr)?.num || 0));\n"
        "        if (Number.isNaN(v)) return '0px';\n"
        "        const cl = Math.max(-CSS_INF_CLAMP, Math.min(CSS_INF_CLAMP, v));\n"
        "        return fmtNum(NONNEG_PROPS.has(prop) ? Math.max(0, cl) : cl) + 'px';\n"
        "      }\n"
        "      const d0 = parseDimVal(fromStr), d1 = parseDimVal(toStr);\n"
        "      if (d0 && d1 && (d0.unit === d1.unit || (d0.unit === '' && d0.num === 0) || (d1.unit === '' && d1.num === 0) || ((d0.unit === 'px' || d1.unit === 'px') && d0.unit !== '%' && d1.unit !== '%' && (d0.num === 0 || d1.num === 0)))) {\n"
        "        const unit = d0.unit || d1.unit;\n"
        "        let val = d0.num + p*(d1.num - d0.num);\n"
        "        if (prop === 'opacity') val = Math.max(0, Math.min(1, val));\n"
        "        else if (prop === 'font-weight') val = Math.max(1, Math.min(1000, val));\n"
        "        else if (NONNEG_PROPS.has(prop)) val = Math.max(0, val);\n"
        "        if (INT_PROPS.has(prop)) val = Math.round(val);\n"
        "        return fmtNum(val) + unit;\n"
        "      }\n"
        "      const l0 = parseCalcLin(fromStr), l1 = parseCalcLin(toStr);\n"
        "      if (l0 && l1) {\n"
        "        const ipx = l0.px + p*(l1.px - l0.px), ipct = l0.pct + p*(l1.pct - l0.pct);\n"
        "        if ((prop === 'fit-tolerance' || prop === 'text-indent') && d0 && d1 && d0.unit !== d1.unit &&\n"
        "            (d0.unit === '%' || d1.unit === '%') && Math.abs(ipct) < 1e-6) {\n"
        "          const _zv = NONNEG_PROPS.has(prop) ? Math.max(0, ipx) : ipx;\n"
        "          if (Math.abs(_zv) < 1e-6) return '0%';\n"
        "          return _zv >= 0 ? `calc(0% + ${fmtNum(_zv)}px)` : `calc(0% - ${fmtNum(Math.abs(_zv))}px)`;\n"
        "        }\n"
        "        const zu = (String(p >= 0.5 ? toStr : fromStr).indexOf('%') >= 0) ? '%' : 'px';\n"
        "        return fmtCalcLin(ipx, ipct, NONNEG_PROPS.has(prop), zu);\n"
        "      }\n"
        "      const fp = String(fromStr).trim().split(/\\s+/), tp = String(toStr).trim().split(/\\s+/);\n"
        "      if (fp.length > 1 && fp.length === tp.length) {\n"
        "        const out = []; for (let i = 0; i < fp.length; i++) out.push(interpVal(prop, fp[i], tp[i], p));\n"
        "        return out.join(' ');\n"
        "      }\n"
        "      return p < 0.5 ? fromStr : toStr;\n"
        "    };\n"
        "    const composeVal = (prop, baseStr, addStr) => {\n"
        "      if (prop === 'grid-template-columns' || prop === 'grid-template-rows') {\n"
        "        const ta = _parseTrackList(baseStr), tb = _parseTrackList(addStr);\n"
        "        if (ta && tb && ta.tracks.length === tb.tracks.length) {\n"
        "          const lead = tb.lead || ta.lead;\n"
        "          const parts = []; if (lead) parts.push(lead);\n"
        "          for (let i=0;i<ta.tracks.length;i++) { parts.push(_composeTrackBreadth(ta.tracks[i].sz, tb.tracks[i].sz)); const af = tb.tracks[i].after || ta.tracks[i].after; if (af) parts.push(af); }\n"
        "          return parts.join(' ');\n"
        "        }\n"
        "        return tb ? _fmtTrackList(tb) : addStr;\n"
        "      }\n"
        "      const d0 = parseDimVal(baseStr), d1 = parseDimVal(addStr);\n"
        "      if (d0 && d1 && (d0.unit === d1.unit || (d0.unit === '' && d0.num === 0) || (d1.unit === '' && d1.num === 0) || ((d0.unit === 'px' || d1.unit === 'px') && d0.unit !== '%' && d1.unit !== '%' && (d0.num === 0 || d1.num === 0)))) {\n"
        "        return fmtNum(d0.num + d1.num) + (d0.unit || d1.unit);\n"
        "      }\n"
        "      const l0 = parseCalcLin(baseStr), l1 = parseCalcLin(addStr);\n"
        "      if (l0 && l1) return fmtCalcLin(l0.px + l1.px, l0.pct + l1.pct, false);\n"
        "      if (d0 && d1 && d0.unit !== d1.unit) return `calc(${baseStr} + ${addStr})`;\n"
        "      return addStr;\n"
        "    };\n"
    "    let cachedStyleKey = '', kfCache = new Map(), kfRankMap = new Map(), kfLayerList = [], kfStyleVer = -1;\n"
    "    let kfStyleLens = new WeakMap(), kfStyleArr = [], kfPrevTxts = [], kfStyleCount = 0;\n"
    "    const findKeyframes = name => {\n"
    "      if (!name || name === 'none' || !document || !document.querySelectorAll) return null;\n"
    "      const _curStVer = globalThis._gravityStyleTextVer || 0;\n"
    "      if (_curStVer === kfStyleVer) return kfCache.get(name) || null;\n"
    "      const styles = document.querySelectorAll('style');\n"
    "      const txts = new Array(styles.length);\n"
    "      let sig = ''; let changed = (styles.length !== kfStyleCount);\n"
    "      let canInc = (styles.length >= kfStyleCount && kfStyleCount > 0);\n"
    "      for (let si = 0; si < styles.length; si++) {\n"
    "        const txt = styles[si].textContent || '';\n"
    "        txts[si] = txt;\n"
    "        sig += String(txt.length) + ';';\n"
    "        if (si < kfStyleCount) {\n"
    "          if (txt !== kfPrevTxts[si]) changed = true;\n"
    "          const prevL = kfStyleLens.get(styles[si]);\n"
    "          if (styles[si] !== kfStyleArr[si] || prevL === undefined || txt.length < prevL || (txt.length === prevL && txt !== kfPrevTxts[si]) || (txt.length > prevL && !txt.startsWith(kfPrevTxts[si]))) canInc = false;\n"
    "        }\n"
    "      }\n"
    "      if (changed || sig !== cachedStyleKey) {\n"
    "        const scanKfsInto = (src, prefix, layerList) => {\n"
    "          let scanAnon=0, p=0;\n"
    "          while(p<src.length){\n"
    "            while(p<src.length&&/\\s/.test(src[p])) p++; if(p>=src.length) break;\n"
    "            if(src.startsWith('@layer', p)||src.startsWith('@scope', p)||src.startsWith('@media', p)||src.startsWith('@supports', p)){\n"
    "              const isLyr=src.startsWith('@layer', p); const kwLen=isLyr?6:(src.startsWith('@scope', p)?6:(src.startsWith('@media', p)?6:9));\n"
    "              const sep=src.slice(p+kwLen).search(/[{;]/); if(sep<0) break;\n"
    "              const hdr=src.slice(p+kwLen, p+kwLen+sep).trim();\n"
    "              if(src[p+kwLen+sep]===';') { p=p+kwLen+sep+1; continue; }\n"
    "              const seg=hdr || ('__a'+(scanAnon++));\n"
    "              const full=isLyr ? (prefix?prefix+'.'+seg:seg) : prefix;\n"
    "              const b0=p+kwLen+sep; let d=1, j=b0+1;\n"
    "              while(j<src.length&&d>0){ if(src[j]==='{') d++; else if(src[j]==='}') d--; j++; }\n"
    "              scanKfsInto(src.slice(b0+1, j-1), full, layerList); p=j; continue;\n"
    "            }\n"
    "            if(src.startsWith('@keyframes', p)){\n"
    "              const lb=src.indexOf('{', p); if(lb<0) break;\n"
    "              const nm=src.slice(p+10, lb).trim();\n"
    "              let d=1, j=lb+1;\n"
    "              while(j<src.length&&d>0){ if(src[j]==='{') d++; else if(src[j]==='}') d--; j++; }\n"
    "              const stops=[]; const bRx=/([^{}]+)\\{([^{}]*)\\}/g; let bm; const bodyTxt=src.slice(lb+1, j-1);\n"
    "              while((bm=bRx.exec(bodyTxt))!==null){\n"
    "                const body={}; let comp=null; for(const decl of bm[2].split(';')){ const ci=decl.indexOf(':'); if(ci>0){ const pk=toKebab(decl.slice(0,ci).trim()); const pv=decl.slice(ci+1).trim(); if(pk==='animation-composition') comp=pv.toLowerCase(); else body[pk]=pv; } }\n"
    "                for(const sp of bm[1].split(',')){ const k=sp.trim().toLowerCase(); const off=k==='from'?0:(k==='to'?1:(k.endsWith('%')?parseFloat(k)/100:NaN)); if(isFinite(off)) stops.push({offset:off, composite:comp, props:body}); }\n"
    "              }\n"
    "              const rk=prefix ? layerList.indexOf(prefix) : 1e9;\n"
    "              const prevRk=kfRankMap.has(nm) ? kfRankMap.get(nm) : -2;\n"
    "              if(rk>=prevRk){ kfRankMap.set(nm, rk); kfCache.set(nm, stops.sort((a,b)=>a.offset-b.offset)); }\n"
    "              p=j; continue;\n"
    "            }\n"
    "            const nb=src.indexOf('{', p); const ns=src.indexOf(';', p);\n"
    "            if(nb>=0&&(ns<0||nb<ns)){ let d=1,j=nb+1; while(j<src.length&&d>0){ if(src[j]==='{') d++; else if(src[j]==='}') d--; j++; } p=j; }\n"
    "            else if(ns>=0){ p=ns+1; } else break;\n"
    "          }\n"
    "        };\n"
    "        if (canInc) {\n"
    "          for (let si = 0; si < styles.length; si++) {\n"
    "            const txt = txts[si];\n"
    "            const prevL = (si < kfStyleCount) ? kfStyleLens.get(styles[si]) : 0;\n"
    "            if (txt.length > prevL) {\n"
    "              const tail = (prevL > 0) ? txt.slice(prevL) : txt;\n"
    "              if (tail.indexOf('@layer') >= 0) { canInc = false; break; }\n"
    "              scanKfsInto(tail, '', kfLayerList);\n"
    "              kfStyleLens.set(styles[si], txt.length);\n"
    "            }\n"
    "          }\n"
    "          if (canInc) { kfStyleArr = Array.from(styles); kfPrevTxts = txts; kfStyleCount = styles.length; }\n"
    "        }\n"
    "        if (!canInc) {\n"
    "          kfCache.clear(); kfRankMap.clear(); kfLayerList = []; const seenLay=new Set(); const anonSeq=[0];\n"
    "          const regLay = nm => { if(!seenLay.has(nm)){ seenLay.add(nm); kfLayerList.push(nm); } };\n"
    "          const scanLay = (src, prefix) => {\n"
    "            let p=0;\n"
    "            while(p<src.length){\n"
    "              while(p<src.length&&/\\s/.test(src[p])) p++; if(p>=src.length) break;\n"
    "              if(src.startsWith('@layer', p)){\n"
    "                const sep=src.slice(p+6).search(/[{;]/); if(sep<0) break;\n"
    "                const hdr=src.slice(p+6, p+6+sep).trim();\n"
    "                const term=src[p+6+sep];\n"
    "                if(term===';'){\n"
    "                  for(const part of hdr.split(',')){ const nm=part.trim(); if(nm) regLay(prefix?prefix+'.'+nm:nm); }\n"
    "                  p=p+6+sep+1; continue;\n"
    "                } else {\n"
    "                  const seg=hdr || ('__a'+(anonSeq[0]++));\n"
    "                  const full=prefix?prefix+'.'+seg:seg;\n"
    "                  const b0=p+6+sep; let d=1, j=b0+1;\n"
    "                  while(j<src.length&&d>0){ if(src[j]==='{') d++; else if(src[j]==='}') d--; j++; }\n"
    "                  scanLay(src.slice(b0+1, j-1), full);\n"
    "                  regLay(full);\n"
    "                  p=j; continue;\n"
    "                }\n"
    "              }\n"
    "              const nb=src.indexOf('{', p); const ns=src.indexOf(';', p);\n"
    "              if(nb>=0&&(ns<0||nb<ns)){ let d=1,j=nb+1; while(j<src.length&&d>0){ if(src[j]==='{') d++; else if(src[j]==='}') d--; j++; } p=j; }\n"
    "              else if(ns>=0){ p=ns+1; } else break;\n"
    "            }\n"
    "          };\n"
    "          const allTxt = txts.join('\\n');\n"
    "          scanLay(allTxt, '');\n"
    "          scanKfsInto(allTxt, '', kfLayerList);\n"
    "          kfStyleLens = new WeakMap();\n"
    "          for (let si = 0; si < styles.length; si++) kfStyleLens.set(styles[si], txts[si].length);\n"
    "          kfStyleArr = Array.from(styles);\n"
    "          kfPrevTxts = txts;\n"
    "          kfStyleCount = styles.length;\n"
    "        }\n"
    "        cachedStyleKey = sig;\n"
    "      }\n"
    "      kfStyleVer = _curStVer;\n"
    "      return kfCache.get(name) || null;\n"
    "    };\n"
    "    let cachedInitMap = null;\n"
    "    const getInitVal = pr => {\n"
    "      if (INITIAL_VAL[pr] !== undefined) return INITIAL_VAL[pr];\n"
    "      if (!cachedInitMap && document && document.createElement) {\n"
    "        cachedInitMap = new Map();\n"
    "        const d = document.createElement('div');\n"
    "        const cs = globalThis.getComputedStyle ? globalThis.getComputedStyle(d) : null;\n"
    "        if (cs) cachedInitMap._cs = cs;\n"
    "      }\n"
    "      if (cachedInitMap && cachedInitMap._cs) return cachedInitMap._cs.getPropertyValue(pr);\n"
    "      return '';\n"
    "    };\n"
    "    const _uaMapCache = new WeakMap();\n"
    "    const getUaVal = (el, pr) => { if(!el||!globalThis._gravityQueryUaCS) return getInitVal(pr); let m=_uaMapCache.get(el); if(!m){ m=new Map(); const raw=globalThis._gravityQueryUaCS(el); for(const part of String(raw||'').split(';')){ const ci=part.indexOf(':'); if(ci>0) m.set(part.slice(0,ci).trim().toLowerCase(), part.slice(ci+1).trim()); } _uaMapCache.set(el,m); } return m.has(pr)?m.get(pr):getInitVal(pr); };\n"
    "    const resolveKw = (el, pr, v, under) => {\n"
    "      if (v === 'initial') return getInitVal(pr);\n"
    "      if (v === 'inherit' && el && el.parentElement) return globalThis.getComputedStyle(el.parentElement).getPropertyValue(pr);\n"
    "      if (v === 'revert' || v === 'revert-layer' || v === 'revert-rule') return getUaVal(el, pr);\n"
    "      if (v === 'unset') return (INHERITED_PROPS.has(pr) && el && el.parentElement) ? globalThis.getComputedStyle(el.parentElement).getPropertyValue(pr) : getInitVal(pr);\n"
    "      return v;\n"
    "    };\n"
    "    const isKw = v => v==='inherit'||v==='initial'||v==='unset'||v==='revert'||v==='revert-layer'||v==='revert-rule';\n"
    "    const SIZING_KWS = new Set(['auto','min-content','max-content','fit-content','stretch','-webkit-fill-available','content']);\n"
    "    const parseSizeBasis = v => {\n"
    "      const s = String(v||'').trim().toLowerCase();\n"
    "      if (s === 'initial' || s === 'unset') return { kind:'kw', kw:'auto', calcSize:false };\n"
    "      if (SIZING_KWS.has(s)) return { kind:'kw', kw:s, calcSize:false };\n"
    "      if (s.startsWith('calc-size(') && s.endsWith(')')) {\n"
    "        let d = 0, cm = -1; const inner = s.slice(10, -1);\n"
    "        for (let i=0;i<inner.length;i++){ const c=inner[i]; if(c==='(') d++; else if(c===')'&&d>0) d--; else if(c===','&&d===0){ cm=i; break; } }\n"
    "        if (cm > 0) {\n"
    "          const b = inner.slice(0, cm).trim();\n"
    "          if (b === 'any') return { kind:'any', kw:'', calcSize:true };\n"
    "          if (SIZING_KWS.has(b)) return { kind:'kw', kw:b, calcSize:true };\n"
    "          return { kind:'num', kw:'', calcSize:true };\n"
    "        }\n"
    "      }\n"
    "      return { kind:'num', kw:'', calcSize:false };\n"
    "    };\n"
    "    const SIZE_PROPS = new Set(['width','height','min-width','max-width','min-height','max-height','flex-basis','inline-size','block-size','min-inline-size','max-inline-size','min-block-size','max-block-size']);\n"
    "    const COMP_SIZE_PROPS = new Set(['min-width','max-width','min-height','max-height','min-inline-size','max-inline-size','min-block-size','max-block-size']);\n"
    "    const _evalSizeExprLin = (expr, szVal) => {\n"
    "      const s = String(expr || '').trim().toLowerCase().replace(/\\bsize\\b/g, '(' + szVal + ')');\n"
    "      const toks = []; let i = 0;\n"
    "      while (i < s.length) {\n"
    "        const c = s[i];\n"
    "        if (/\\s/.test(c)) { i++; continue; }\n"
    "        if ('+-*/()'.indexOf(c) >= 0) { toks.push(c); i++; continue; }\n"
    "        const m = s.slice(i).match(/^(\\d*\\.?\\d+(?:e[+-]?\\d+)?)(px)?/);\n"
    "        if (!m) return NaN;\n"
    "        toks.push(parseFloat(m[1])); i += m[0].length;\n"
    "      }\n"
    "      let pos = 0;\n"
    "      const pExpr = () => { let v = pTerm(); while (pos < toks.length && (toks[pos] === '+' || toks[pos] === '-')) { const op = toks[pos++]; const r = pTerm(); v = op === '+' ? v + r : v - r; } return v; };\n"
    "      const pTerm = () => { let v = pFac(); while (pos < toks.length && (toks[pos] === '*' || toks[pos] === '/')) { const op = toks[pos++]; const r = pFac(); v = op === '*' ? v * r : v / r; } return v; };\n"
    "      const pFac = () => { if (toks[pos] === '+') { pos++; return pFac(); } if (toks[pos] === '-') { pos++; return -pFac(); } if (toks[pos] === '(') { pos++; const v = pExpr(); if (toks[pos] === ')') pos++; return v; } const t = toks[pos++]; return typeof t === 'number' ? t : NaN; };\n"
    "      const out = pExpr(); return pos === toks.length ? out : NaN;\n"
    "    };\n"
    "    const _parseAffineSize = (raw, el, pr) => {\n"
    "      let s = String(raw || '').trim().toLowerCase();\n"
    "      if (!s) return null;\n"
    "      const _noAuto = (pr === 'max-width' || pr === 'max-height' || pr === 'max-inline-size' || pr === 'max-block-size');\n"
    "      if (s === 'initial' || s === 'unset') { if (_noAuto) return null; s = 'auto'; }\n"
    "      if (s === 'auto' && _noAuto) return null;\n"
    "      if (SIZING_KWS.has(s)) return { basis: s, a: 0, b: 1, kwOnly: true, fromCalc: false };\n"
    "      if (s.startsWith('calc-size(') && s.endsWith(')')) {\n"
    "        let d = 0, cm = -1; const inner = s.slice(10, -1);\n"
    "        for (let i = 0; i < inner.length; i++) { const c = inner[i]; if (c === '(') d++; else if (c === ')' && d > 0) d--; else if (c === ',' && d === 0) { cm = i; break; } }\n"
    "        if (cm > 0) {\n"
    "          const b = inner.slice(0, cm).trim(), ex = inner.slice(cm + 1).trim();\n"
    "          const y0 = _evalSizeExprLin(ex, 0), y1 = _evalSizeExprLin(ex, 1);\n"
    "          if (Number.isFinite(y0) && Number.isFinite(y1)) {\n"
    "            if (b === 'any' || SIZING_KWS.has(b)) return { basis: b, a: y0, b: y1 - y0, kwOnly: false, fromCalc: true };\n"
    "            const bd = parseDimVal(b);\n"
    "            if (bd && (bd.unit === 'px' || (bd.unit === '' && bd.num === 0))) return { basis: 'any', a: y0 + (y1 - y0) * bd.num, b: 0, kwOnly: false, fromCalc: true };\n"
    "          }\n"
    "        }\n"
    "        return null;\n"
    "      }\n"
    "      const d = parseDimVal(s);\n"
    "      if (d && (d.unit === 'px' || (d.unit === '' && d.num === 0))) return { basis: 'any', a: d.num, b: 0, kwOnly: false, fromCalc: false };\n"
    "      if (el && pr && /\\d(?:em|rem|lh|vw|vh|cm|mm|in|pc|pt)\\b/i.test(s)) {\n"
    "        const r = resolveCssValDirect(el, pr, s);\n"
    "        const dr = parseDimVal(r);\n"
    "        if (dr && (dr.unit === 'px' || (dr.unit === '' && dr.num === 0))) return { basis: 'any', a: dr.num, b: 0, kwOnly: false, fromCalc: false };\n"
    "      }\n"
    "      return null;\n"
    "    };\n"
    "    const _fmtAffineSize = af => {\n"
    "      if (af.basis === 'any' && Math.abs(af.b) < 1e-6) return fmtNum(af.a) + 'px';\n"
    "      if (af.kwOnly && Math.abs(af.a) < 1e-6 && Math.abs(af.b - 1) < 1e-6) return af.basis;\n"
    "      return `calc-size(${af.basis}, ${fmtNum(af.a)}px + ${fmtNum(af.b)} * size)`;\n"
    "    };\n"
    "    const _composeAffineSize = (u, k) => {\n"
    "      if (!u || !k) return k || u;\n"
    "      if (k.basis === 'any') return { basis: u.basis, a: u.a + k.a, b: u.b + k.b, kwOnly: false };\n"
    "      if (u.basis === 'any') return { basis: k.basis, a: u.a + k.a, b: u.b + k.b, kwOnly: false };\n"
    "      if (u.basis === k.basis) return { basis: u.basis, a: u.a + k.a, b: u.b + k.b, kwOnly: false };\n"
    "      return k;\n"
    "    };\n"
    "    const _interpAffineSize = (a0, a1, p, allowKw, el, pr) => {\n"
    "      if (!a0 || !a1) return null;\n"
    "      const okBasis = (a0.basis === a1.basis) || (a0.basis === 'any') || (a1.basis === 'any');\n"
    "      const hasKw = (a0.basis !== 'any') || (a1.basis !== 'any');\n"
    "      const _afHasCalc = !!(a0.fromCalc || a1.fromCalc);\n"
    "      const needsAllow = hasKw && (a0.kwOnly || a1.kwOnly) && !_afHasCalc;\n"
    "      if (!okBasis || (needsAllow && !allowKw)) {\n"
    "        const pick = p < 0.5 ? a0 : a1;\n"
    "        if (pick.kwOnly && pick.basis === 'auto' && el && (pr === 'min-width' || pr === 'min-height')) return resolveCssValDirect(el, pr, 'auto');\n"
    "        return _fmtAffineSize(pick);\n"
    "      }\n"
    "      const outB = (a0.basis !== 'any') ? a0.basis : a1.basis;\n"
    "      return _fmtAffineSize({ basis: outB, a: a0.a + p * (a1.a - a0.a), b: a0.b + p * (a1.b - a0.b), kwOnly: false, fromCalc: _afHasCalc });\n"
    "    };\n"
    "    const canInterpolateSize = (el, pr, raw0, raw1, map) => {\n"
    "      if (!SIZE_PROPS.has(pr)) return true;\n"
    "      const b0 = parseSizeBasis(normKfVal(pr, raw0)), b1 = parseSizeBasis(normKfVal(pr, raw1));\n"
    "      if (b0.kind === 'kw' && b1.kind === 'kw') return b0.kw === b1.kw && (b0.calcSize || b1.calcSize || (map && map.get('interpolate-size') === 'allow-keywords'));\n"
    "      if ((b0.kind === 'kw') !== (b1.kind === 'kw')) {\n"
    "        if (b0.calcSize || b1.calcSize) return true;\n"
    "        return !!(map && map.get('interpolate-size') === 'allow-keywords');\n"
    "      }\n"
    "      return true;\n"
    "    };\n"
    "    const SIZE_RES_CACHE_LIMIT = 512;\n"
    "    const sizeResCache = new Map();\n"
    "    const resolveCssValDirect = (el, pr, v, selfFontPx) => {\n"
    "      if (selfFontPx && pr && pr.startsWith('font-') && /\\dem\\b/i.test(String(v || ''))) {\n"
    "        const sf = parseFloat(selfFontPx);\n"
    "        if (Number.isFinite(sf) && sf > 0) v = String(v).replace(/(-?\\d*\\.?\\d+)em\\b/gi, (_, n) => (parseFloat(n) * sf) + 'px');\n"
    "      }\n"
    "      const b = parseSizeBasis(v);\n"
    "      const vs = String(v || '');\n"
    "      const hasSib = vs.indexOf('sibling-index') >= 0 || vs.indexOf('sibling-count') >= 0;\n"
    "      const hasRand = /\\brandom(?:-item)?\\s*\\(/i.test(vs);\n"
    "      const hasMathOrRel = hasRand || /\\b(?:sign|abs|round|mod|rem|pow|sqrt|hypot|log|exp|sin|cos|tan|asin|acos|atan|atan2|progress)\\s*\\(/i.test(vs) || /\\brepeat\\s*\\(\\s*auto-(?:fill|fit)\\b/i.test(vs) || /\\d(?:em|rem|ex|rex|cap|rcap|ch|rch|ic|ric|lh|rlh|vw|vh|vi|vb|vmin|vmax|svw|svh|lvw|lvh|dvw|dvh|cqw|cqh|cm|mm|q|in|pc|pt)\\b/i.test(vs);\n"
    "      const _hasPctSz = (pr === 'width' || pr === 'height' || pr === 'left' || pr === 'right' || pr === 'top' || pr === 'bottom') && vs.indexOf('%') >= 0;\n"
    "      if (b.kind === 'kw' || b.calcSize || hasSib || hasMathOrRel || _hasPctSz) {\n"
    "        const hasKids = !!(el && el.children && el.children.length > 0);\n"
    "        const pEl = el ? el.parentElement : null;\n"
    "        let ownStyle = '';\n"
    "        if (el && el.getAttribute) {\n"
    "          const rawSt = el.getAttribute('style') || '';\n"
    "          if (rawSt) {\n"
    "            const kept = [];\n"
    "            for (const decl of rawSt.split(';')) {\n"
    "              const ci = decl.indexOf(':'); if (ci < 0) continue;\n"
    "              const dk = decl.slice(0, ci).trim().toLowerCase();\n"
    "              if (!dk || dk === pr || dk.startsWith('animation') || dk.startsWith('transition')) continue;\n"
    "              kept.push(dk + ':' + decl.slice(ci + 1).trim());\n"
    "            }\n"
    "            ownStyle = kept.join(';');\n"
    "          }\n"
    "        }\n"
    "        const cacheOk = !hasSib && !hasKids && !hasRand && el;\n"
    "        let cKey = '';\n"
    "        if (cacheOk) {\n"
    "          let sheetSig = '';\n"
    "          if (document && document.styleSheets) {\n"
    "            const ss = document.styleSheets;\n"
    "            sheetSig = String(ss.length);\n"
    "            for (let si = 0; si < ss.length; si++) sheetSig += ':' + ((ss[si] && ss[si]._cssText) ? ss[si]._cssText.length : 0);\n"
    "          }\n"
    "          let ancSig = '';\n"
    "          for (let cur = pEl; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
    "            ancSig += (cur.tagName||'') + '.' + (cur.className||'') + '[' + (cur.getAttribute('style')||'') + ']>';\n"
    "          }\n"
    "          cKey = sheetSig + '|' + (el.tagName||'') + '|' + (el.className||'') + '|' + (el.previousElementSibling ? '1' : '0') + '|' + ownStyle + '|' + ancSig + '|' + pr + '|' + v;\n"
    "          if (sizeResCache.has(cKey)) return sizeResCache.get(cKey);\n"
    "        }\n"
    "        const prev = el.getAttribute('style');\n"
    "        globalThis._gravitySkipOverlay = true;\n"
    "        let res = v;\n"
    "        try {\n"
    "          if (hasRand && pr.startsWith('--')) el.style.setProperty('animation-name', 'none');\n"
    "          el.style.setProperty(pr, v);\n"
    "          res = globalThis.getComputedStyle(el).getPropertyValue(pr);\n"
    "        } finally {\n"
    "          if (prev === null) el.removeAttribute('style'); else el.setAttribute('style', prev);\n"
    "          globalThis._gravitySkipOverlay = false;\n"
    "        }\n"
    "        if (cacheOk) { if (sizeResCache.size >= SIZE_RES_CACHE_LIMIT) sizeResCache.clear(); sizeResCache.set(cKey, res); }\n"
    "        return res;\n"
    "      }\n"
    "      return v;\n"
    "    };\n";
    static constexpr std::string_view kBootDomTraversalPart1cJs =
    "    const animMap = new WeakMap(); const transMap = new WeakMap(); const snapMap = new WeakMap(); const kwSnapMap = new WeakMap(); const rawSizeMap = new WeakMap();\n"
    "    const captureSizeKws = el => {\n"
    "      const m = new Map();\n"
    "      if (globalThis._gravitySizeKeyword) {\n"
    "        for (const sp of SIZE_PROPS) { const kv = globalThis._gravitySizeKeyword(el, sp); if (kv) m.set(sp, kv); }\n"
    "      }\n"
    "      return m;\n"
    "    };\n"
    "    const getArr = (wm, el) => { let a = wm.get(el); if (!a) { a = []; wm.set(el, a); } return a; };\n"
    "    globalThis._gravityOnStyleSet = (el, prop, nextRaw) => {\n"
    "      if (globalThis._gravitySkipOverlay) return;\n"
    "      const _isSzSet = SIZE_PROPS.has(prop);\n"
    "      const _prevRmVal = _isSzSet ? ((rawSizeMap.get(el) && rawSizeMap.get(el).get(prop)) || '') : '';\n"
    "      if (_isSzSet) { let rm = rawSizeMap.get(el); if (!rm) { rm = new Map(); rawSizeMap.set(el, rm); } const rv = String(nextRaw || '').trim().toLowerCase(); if (rv) rm.set(prop, rv); else rm.delete(prop); }\n"
    "      if (!prop || prop.startsWith('animation') || prop.startsWith('transition')) return;\n"
    "      let snap = snapMap.get(el);\n"
    "      if (!snap && el && el.isConnected && globalThis.getComputedStyle) { globalThis.getComputedStyle(el).getPropertyValue('transition-duration'); snap = snapMap.get(el); }\n"
    "      if (!snap) return;\n"
    "      let tp = el.style.getPropertyValue('transition-property') || snap.get('transition-property') || '';\n"
    "      let td = parseTimeMs(el.style.getPropertyValue('transition-duration') || snap.get('transition-duration') || '');\n"
    "      let shDelay = '', shEase = '';\n"
    "      if (!td || td <= 0) {\n"
    "        const trSh = el.style.getPropertyValue('transition') || snap.get('transition') || '';\n"
    "        if (trSh) {\n"
    "          const dm = trSh.match(/(-?\\d*\\.?\\d+)(ms|s)/i);\n"
    "          if (dm) {\n"
    "            td = parseFloat(dm[1]) * (dm[2].toLowerCase() === 's' ? MS_PER_SEC : 1);\n"
    "            const toks = trSh.trim().split(/\\s+/);\n"
    "            if (!tp && toks[0] && !/^-?\\d/.test(toks[0])) tp = toks[0];\n"
    "            for (const tk of toks) { const tl = tk.toLowerCase(); if (tl==='linear'||tl==='ease'||tl==='ease-in'||tl==='ease-out'||tl==='ease-in-out') shEase = tl; }\n"
    "          }\n"
    "        }\n"
    "      }\n"
    "      if (!td || td <= 0) return;\n"
    "      const tps = tp ? tp.split(',').map(x=>x.trim()) : ['all'];\n"
    "      if (!tps.includes('all') && !tps.includes(prop)) return;\n"
    "      const prev = snap.has(prop) ? snap.get(prop) : '';\n"
    "      const tbv = el.style.getPropertyValue('transition-behavior') || snap.get('transition-behavior') || '';\n"
    "      const allowDisc = (tbv.toLowerCase() === 'allow-discrete');\n"
    "      const prevN = normKfVal(prop, prev), nextN = normKfVal(prop, nextRaw);\n"
    "      const prevRaw = _prevRmVal || el.style.getPropertyValue(prop) || ((_isSzSet && globalThis._gravitySizeKeyword) ? globalThis._gravitySizeKeyword(el, prop) : '');\n"
    "      const _isSzCompPair = COMP_SIZE_PROPS.has(prop) && !!_parseAffineSize(prevRaw || prevN, el, prop) && (!nextRaw || !!_parseAffineSize(nextRaw || nextN, el, prop));\n"
    "      const _isCalcSzTr = _isSzSet && (parseSizeBasis(prevRaw || prevN).calcSize || parseSizeBasis(nextRaw || nextN).calcSize);\n"
    "      const isNumOrCol = !!(parseColorVal(prevN) && parseColorVal(nextN)) || !!(parseDimVal(prevN) && parseDimVal(nextN)) || !!(parseCalcLin(prevN) && parseCalcLin(nextN)) || ((_isInfCalc(prevN) || _isInfCalc(nextN)) && (!!parseDimVal(prevN) || _isInfCalc(prevN)) && (!!parseDimVal(nextN) || _isInfCalc(nextN))) || (_isGridTrackProp(prop) && _canInterpTrackLists(prevN, nextN)) || _isSzCompPair || _isCalcSzTr;\n"
    "      if (!isNumOrCol && !allowDisc) return;\n"
    "      const delay = parseTimeMs(el.style.getPropertyValue('transition-delay') || snap.get('transition-delay') || shDelay);\n"
    "      const easing = el.style.getPropertyValue('transition-timing-function') || snap.get('transition-timing-function') || shEase || 'ease';\n"
    "      const trs = getArr(transMap, el);\n"
    "      const idx = trs.findIndex(t=>t.prop===prop); const rec = { prop, from: prevN, fromRaw: prevRaw, to: nextN, toRaw: nextRaw || '', dur: td, delay, easing, startTime: globalThis.performance.now(), _animObj: idx>=0 ? trs[idx]._animObj : null };\n"
    "      if (!rec._animObj) rec._animObj = { transitionProperty: prop, playState: 'running', finished: Promise.resolve(), ready: Promise.resolve(), _el: el };\n"
    "      if (idx >= 0) trs[idx] = rec; else trs.push(rec);\n"
    "    };\n"
    "    const _omPxFactor = (u, fontPx) => {\n"
    "      const PX_PER_IN = 96, PT_PER_IN = 72, PC_PER_IN = 6, CM_PER_IN = 2.54, MM_PER_IN = 25.4, Q_PER_IN = 101.6;\n"
    "      if (u === 'px') return 1; if (u === 'em' || u === 'rem') return fontPx;\n"
    "      if (u === 'in') return PX_PER_IN; if (u === 'pt') return PX_PER_IN / PT_PER_IN;\n"
    "      if (u === 'pc') return PX_PER_IN / PC_PER_IN; if (u === 'cm') return PX_PER_IN / CM_PER_IN;\n"
    "      if (u === 'mm') return PX_PER_IN / MM_PER_IN; if (u === 'q') return PX_PER_IN / Q_PER_IN;\n"
    "      return NaN;\n"
    "    };\n"
    "    const _omFmtN = n => { const r = Math.round(n * 1e6) / 1e6; return String(Object.is(r, -0) ? 0 : r); };\n"
    "    const _omSplitTop = s => {\n"
    "      const out = []; let d = 0, st = 0;\n"
    "      for (let i = 0; i < s.length; i++) { const c = s[i]; if (c === '(') d++; else if (c === ')' && d > 0) d--; else if (c === ',' && d === 0) { out.push(s.slice(st, i).trim()); st = i + 1; } }\n"
    "      if (st <= s.length) out.push(s.slice(st).trim());\n"
    "      return out;\n"
    "    };\n"
    "    const _omParseExpr = (raw, fontPx) => {\n"
    "      const s = String(raw || '').trim().toLowerCase();\n"
    "      const toks = []; let i = 0;\n"
    "      while (i < s.length) {\n"
    "        const c = s[i];\n"
    "        if (/\\s/.test(c)) { i++; continue; }\n"
    "        if (c === '(') {\n"
    "          let d = 1, j = i + 1; while (j < s.length && d > 0) { if (s[j] === '(') d++; else if (s[j] === ')') d--; j++; }\n"
    "          toks.push({ k: 'paren', v: s.slice(i + 1, j - 1) }); i = j; continue;\n"
    "        }\n"
    "        if ('+-*/'.indexOf(c) >= 0) { toks.push({ k: 'op', v: c }); i++; continue; }\n"
    "        const idm = s.slice(i).match(/^([a-z-]+)\\s*\\(/);\n"
    "        if (idm) {\n"
    "          const fn = idm[1]; const open = i + idm[0].length - 1; let d = 1, j = open + 1;\n"
    "          while (j < s.length && d > 0) { if (s[j] === '(') d++; else if (s[j] === ')') d--; j++; }\n"
    "          toks.push({ k: 'fn', fn, args: _omSplitTop(s.slice(open + 1, j - 1)) }); i = j; continue;\n"
    "        }\n"
    "        const dm = s.slice(i).match(/^(\\d*\\.?\\d+(?:e[+-]?\\d+)?)(px|em|rem|in|pt|pc|cm|mm|q|%)?/);\n"
    "        if (dm) {\n"
    "          const num = parseFloat(dm[1]), u = dm[2] || '';\n"
    "          if (!u) toks.push({ k: 'n', n: num });\n"
    "          else if (u === '%') toks.push({ k: 'd', n: num, u: '%' });\n"
    "          else { const f = _omPxFactor(u, fontPx); toks.push(Number.isFinite(f) ? { k: 'd', n: num * f, u: 'px' } : { k: 'd', n: num, u }); }\n"
    "          i += dm[0].length; continue;\n"
    "        }\n"
    "        const km = s.slice(i).match(/^[a-z-]+/);\n"
    "        if (km) { toks.push({ k: 'id', v: km[0] }); i += km[0].length; continue; }\n"
    "        return null;\n"
    "      }\n"
    "      let pos = 0;\n"
    "      const pExpr = () => {\n"
    "        const terms = []; let sgn = 1;\n"
    "        while (pos < toks.length) {\n"
    "          if (toks[pos].k === 'op' && (toks[pos].v === '+' || toks[pos].v === '-')) { sgn = toks[pos++].v === '-' ? -1 : 1; }\n"
    "          const f = pTerm(); if (!f) return null;\n"
    "          terms.push(sgn === -1 ? _omNeg(f) : f); sgn = 1;\n"
    "          if (pos >= toks.length || toks[pos].k !== 'op' || (toks[pos].v !== '+' && toks[pos].v !== '-')) break;\n"
    "        }\n"
    "        return terms.length === 1 ? terms[0] : (terms.length > 1 ? { t: 'sum', a: terms } : null);\n"
    "      };\n"
    "      const pTerm = () => {\n"
    "        const facs = []; let inv = false;\n"
    "        let f = pFac(); if (!f) return null; facs.push(f);\n"
    "        while (pos < toks.length && toks[pos].k === 'op' && (toks[pos].v === '*' || toks[pos].v === '/')) {\n"
    "          inv = (toks[pos++].v === '/');\n"
    "          const r = pFac(); if (!r) return null;\n"
    "          if (inv && r.t === 'num') facs.push({ t: 'num', n: 1 / r.n, paren: true });\n"
    "          else if (inv) facs.push({ t: 'inv', x: r });\n"
    "          else facs.push(r);\n"
    "        }\n"
    "        return facs.length === 1 ? facs[0] : { t: 'mul', a: facs };\n"
    "      };\n"
    "      const pFac = () => {\n"
    "        if (pos >= toks.length) return null;\n"
    "        const tk = toks[pos++];\n"
    "        if (tk.k === 'op' && tk.v === '-') { const x = pFac(); return x ? _omNeg(x) : null; }\n"
    "        if (tk.k === 'op' && tk.v === '+') return pFac();\n"
    "        if (tk.k === 'n') return { t: 'num', n: tk.n };\n"
    "        if (tk.k === 'd') return { t: 'dim', n: tk.n, u: tk.u };\n"
    "        if (tk.k === 'id' && tk.v === 'size') return { t: 'sz' };\n"
    "        if (tk.k === 'paren') return _omParseExpr(tk.v, fontPx);\n"
    "        if (tk.k === 'fn') {\n"
    "          const pArgs = tk.args.map(a => _omParseExpr(a, fontPx));\n"
    "          if (pArgs.some(a => !a)) return null;\n"
    "          if ((tk.fn === 'min' || tk.fn === 'max') && pArgs.every(a => a.t === 'dim' && a.u === pArgs[0].u)) {\n"
    "            const vals = pArgs.map(a => a.n);\n"
    "            return { t: 'dim', n: tk.fn === 'min' ? Math.min(...vals) : Math.max(...vals), u: pArgs[0].u };\n"
    "          }\n"
    "          return { t: 'fn', fn: tk.fn, a: pArgs };\n"
    "        }\n"
    "        return null;\n"
    "      };\n"
    "      const res = pExpr(); return (pos === toks.length && res) ? res : null;\n"
    "    };\n"
    "    const _omNeg = nd => {\n"
    "      if (nd.t === 'num') return { t: 'num', n: -nd.n, paren: nd.paren };\n"
    "      if (nd.t === 'dim') return { t: 'dim', n: -nd.n, u: nd.u };\n"
    "      if (nd.t === 'mul') return { t: 'mul', a: nd.a.map((x, idx) => idx === 0 ? _omNeg(x) : x) };\n"
    "      return { t: 'mul', a: [{ t: 'num', n: -1 }, nd] };\n"
    "    };\n"
    "    const _omScale = (nd, k) => {\n"
    "      if (nd.t === 'dim') return { t: 'dim', n: nd.n * k, u: nd.u };\n"
    "      if (nd.t === 'num') return { t: 'num', n: nd.n * k };\n"
    "      if (nd.t === 'mul' && nd.a.length === 2 && nd.a[0].t === 'num') return { t: 'mul', a: [{ t: 'num', n: nd.a[0].n * k }, nd.a[1]], paren: true };\n"
    "      if (nd.t === 'mul' && nd.a.length === 2 && nd.a[1].t === 'num') return { t: 'mul', a: [{ t: 'num', n: nd.a[1].n * k }, nd.a[0]], paren: true };\n"
    "      return { t: 'mul', a: [{ t: 'num', n: k }, nd], paren: true };\n"
    "    };\n"
    "    const _omSubstSz = (outer, inner) => {\n"
    "      if (outer.t === 'sz') {\n"
    "        const markP = n => n.t === 'mul' ? { t: 'mul', a: n.a.map(markP), paren: true } : (n.t === 'sum' ? { t: 'sum', a: n.a.map(markP) } : n);\n"
    "        return markP(inner);\n"
    "      }\n"
    "      if (outer.t === 'sum') return { t: 'sum', a: outer.a.map(x => _omSubstSz(x, inner)) };\n"
    "      if (outer.t === 'mul') return { t: 'mul', a: outer.a.map(x => _omSubstSz(x, inner)), paren: true };\n"
    "      if (outer.t === 'fn') return { t: 'fn', fn: outer.fn, a: outer.a.map(x => _omSubstSz(x, inner)) };\n"
    "      return outer;\n"
    "    };\n"
    "    const _omIsPureLin = nd => {\n"
    "      if (nd.t === 'dim') return nd.u === 'px' ? { px: nd.n, pct: 0, sz: 0 } : (nd.u === '%' ? { px: 0, pct: nd.n, sz: 0 } : null);\n"
    "      if (nd.t === 'sz') return { px: 0, pct: 0, sz: 1 };\n"
    "      if (nd.t === 'sum') { let px=0,pct=0,sz=0; for (const x of nd.a) { const l=_omIsPureLin(x); if(!l) return null; px+=l.px; pct+=l.pct; sz+=l.sz; } return {px,pct,sz}; }\n"
    "      if (nd.t === 'mul' && nd.a.length === 2) {\n"
    "        const n0 = nd.a[0].t === 'num' ? nd.a[0].n : (nd.a[1].t === 'num' ? nd.a[1].n : NaN);\n"
    "        const o = nd.a[0].t === 'num' ? nd.a[1] : nd.a[0];\n"
    "        if (!Number.isFinite(n0)) return null;\n"
    "        const l = _omIsPureLin(o); return l ? { px: l.px*n0, pct: l.pct*n0, sz: l.sz*n0 } : null;\n"
    "      }\n"
    "      return null;\n"
    "    };\n"
    "    const _omOrd = nd => {\n"
    "      if (nd.t === 'dim') return nd.u === '%' ? 0 : 1;\n"
    "      if (nd.t === 'fn') return 2;\n"
    "      if (nd.t === 'sz') return 3;\n"
    "      if (nd.t === 'mul') return nd.a.some(x => x.t === 'fn') ? 2 : 3;\n"
    "      return 4;\n"
    "    };\n"
    "    const _omFmt = (nd, inSum) => {\n"
    "      if (nd.t === 'num') return _omFmtN(nd.n);\n"
    "      if (nd.t === 'dim') return _omFmtN(nd.n) + nd.u;\n"
    "      if (nd.t === 'sz') return 'size';\n"
    "      if (nd.t === 'fn') return nd.fn + '(' + nd.a.map(x => _omFmt(x, false)).join(', ') + ')';\n"
    "      if (nd.t === 'mul') {\n"
    "        const fs = nd.a.slice();\n"
    "        if (fs.length === 2 && fs[1].t === 'num' && fs[0].t !== 'num') { const tmp = fs[0]; fs[0] = fs[1]; fs[1] = tmp; }\n"
    "        const hasP = nd.paren || fs.some(x => x.paren);\n"
    "        const body = fs.map(x => x.t === 'sum' ? ('(' + _omFmt(x, true) + ')') : _omFmt(x, false)).join(' * ');\n"
    "        return ((inSum && hasP) || (fs.length === 2 && fs[0].t === 'num' && fs[0].paren && fs[1].t === 'sz')) ? ('(' + body + ')') : body;\n"
    "      }\n"
    "      if (nd.t === 'sum') {\n"
    "        const flat = [];\n"
    "        const pushF = x => { if (x.t === 'sum') x.a.forEach(pushF); else flat.push(x); };\n"
    "        nd.a.forEach(pushF);\n"
    "        const parts = flat.sort((a, b) => _omOrd(a) - _omOrd(b));\n"
    "        return parts.map(x => _omFmt(x, true)).join(' + ');\n"
    "      }\n"
    "      return '';\n"
    "    };\n"
    "    const _omParseCS = (raw, fontPx) => {\n"
    "      const s = String(raw || '').trim().toLowerCase();\n"
    "      if (SIZING_KWS.has(s)) return { basis: s, expr: { t: 'sz' }, fromKw: true };\n"
    "      const d = s.match(/^(-?\\d*\\.?\\d+(?:e[+-]?\\d+)?)(px|em|rem|in|pt|pc|cm|mm|q|%)?$/);\n"
    "      if (d) {\n"
    "        const num = parseFloat(d[1]), u = d[2] || '';\n"
    "        const px = u === '' ? num : (u === '%' ? NaN : num * _omPxFactor(u, fontPx));\n"
    "        if (u === '%') return { basis: 'any', expr: { t: 'dim', n: num, u: '%' }, fromNum: true };\n"
    "        if (Number.isFinite(px)) return { basis: 'any', expr: { t: 'dim', n: px, u: 'px' }, fromNum: true };\n"
    "      }\n"
    "      if (s.startsWith('calc-size(') && s.endsWith(')')) {\n"
    "        const parts = _omSplitTop(s.slice(10, -1));\n"
    "        if (parts.length === 2) {\n"
    "          const bRaw = parts[0], eRaw = parts[1];\n"
    "          let basis = bRaw;\n"
    "          if (bRaw.startsWith('calc-size(')) { const ib = _omParseCS(bRaw, fontPx); if (!ib) return null; basis = ib; }\n"
    "          else if (bRaw !== 'any' && !SIZING_KWS.has(bRaw)) {\n"
    "            const bm = bRaw.match(/^(-?\\d*\\.?\\d+)(px|em|rem|in|pt|pc|cm|mm|q|%)?$/);\n"
    "            if (bm) { const bu = bm[2] || 'px'; basis = (bu === '%') ? (_omFmtN(parseFloat(bm[1])) + '%') : (_omFmtN(parseFloat(bm[1]) * _omPxFactor(bu, fontPx)) + 'px'); }\n"
    "          }\n"
    "          const ex = _omParseExpr(eRaw, fontPx);\n"
    "          if (ex) return { basis, expr: ex };\n"
    "        }\n"
    "      }\n"
    "      return null;\n"
    "    };\n"
    "    const _omFmtCS = cs => {\n"
    "      const bStr = (typeof cs.basis === 'string') ? cs.basis : _omFmtCS(cs.basis);\n"
    "      return `calc-size(${bStr}, ${_omFmt(cs.expr, false)})`;\n"
    "    };\n"
    "    const _omBasisVal = b => {\n"
    "      if (typeof b !== 'string') return null;\n"
    "      const m = b.match(/^(-?\\d*\\.?\\d+)(px|%)$/);\n"
    "      return m ? { n: parseFloat(m[1]), u: m[2] } : null;\n"
    "    };\n"
    "    const _omExpandNested = cs => {\n"
    "      if (typeof cs.basis === 'string') return cs;\n"
    "      const inner = _omExpandNested(cs.basis);\n"
    "      const ibv = _omBasisVal(inner.basis);\n"
    "      if (inner.basis === 'any') return { basis: 'any', expr: _omSubstSz(cs.expr, inner.expr) };\n"
    "      if (ibv) return { basis: inner.basis, expr: _omSubstSz(cs.expr, inner.expr) };\n"
    "      return { basis: inner.basis, expr: _omSubstSz(cs.expr, inner.expr) };\n"
    "    };\n"
    "    const _omInterpCS = (c0, c1, p) => {\n"
    "      let b0 = typeof c0.basis === 'string' ? c0.basis : null;\n"
    "      let b1 = typeof c1.basis === 'string' ? c1.basis : null;\n"
    "      if (!b0 || !b1) {\n"
    "        if (!c0.fromNum && !c0.fromKw && typeof c0.basis !== 'string' || !c1.fromNum && !c1.fromKw && typeof c1.basis !== 'string') {\n"
    "          if (c0.fromNum || c1.fromNum) {\n"
    "            const nc = c0.fromNum ? c0 : c1, cc = c0.fromNum ? c1 : c0;\n"
    "            const nPct = c0.fromNum ? (1 - p) : p, cPct = c0.fromNum ? p : (1 - p);\n"
    "            const res = { t: 'sum', a: [_omScale(nc.expr, nPct), _omScale(cc.expr, cPct)] };\n"
    "            const outB = typeof cc.basis === 'string' ? cc.basis : cc.basis;\n"
    "            return _omFmtCS({ basis: outB, expr: res });\n"
    "          }\n"
    "        }\n"
    "      }\n"
    "      const e0 = _omExpandNested(c0), e1 = _omExpandNested(c1);\n"
    "      const v0 = _omBasisVal(e0.basis), v1 = _omBasisVal(e1.basis);\n"
    "      const _isNestPct = (typeof c1.basis !== 'string' && _omBasisVal(e0.basis)?.u === '%' && _omBasisVal(e1.basis)?.u === '%');\n"
    "      if ((v0 || e0.basis === 'any') && (v1 || e1.basis === 'any') && !_isNestPct) {\n"
    "        const ev = (expr, bv) => {\n"
    "          if (expr.t === 'dim') return { px: expr.u === 'px' ? expr.n : 0, pct: expr.u === '%' ? expr.n : 0 };\n"
    "          if (expr.t === 'sz' && bv) return { px: bv.u === 'px' ? bv.n : 0, pct: bv.u === '%' ? bv.n : 0 };\n"
    "          const l = _omIsPureLin(expr);\n"
    "          if (l) return { px: l.px + (bv && bv.u === 'px' ? l.sz * bv.n : 0), pct: l.pct + (bv && bv.u === '%' ? l.sz * bv.n : 0) };\n"
    "          return null;\n"
    "        };\n"
    "        const r0 = ev(e0.expr, v0), r1 = ev(e1.expr, v1);\n"
    "        if (r0 && r1) {\n"
    "          const px = (1 - p) * r0.px + p * r1.px, pct = (1 - p) * r0.pct + p * r1.pct;\n"
    "          if (Math.abs(pct) < 1e-6) return `calc-size(any, ${_omFmtN(px)}px)`;\n"
    "          if (Math.abs(px) < 1e-6) return `calc-size(100%, ${_omFmtN(pct / 100)} * size)`;\n"
    "          return `calc-size(100%, ${_omFmtN(px)}px + (${_omFmtN(pct / 100)} * size))`;\n"
    "        }\n"
    "      }\n"
    "      const s0 = e0.basis !== 'any' ? e0.basis : e1.basis;\n"
    "      const l0 = _omIsPureLin(e0.expr), l1 = _omIsPureLin(e1.expr);\n"
    "      const _isNestedC1 = (typeof c1.basis !== 'string');\n"
    "      const _keepNested = (typeof c0.basis !== 'string' || _isNestedC1);\n"
    "      const _foldMinSz = (nd) => {\n"
    "        if (nd.t === 'sum') {\n"
    "          const noMulSum = !nd.a.some(x => x.t === 'mul' && x.a.some(y => y.t === 'sum'));\n"
    "          const l = noMulSum ? _omIsPureLin(nd) : null;\n"
    "          if (l && Math.abs(l.pct) < 1e-6) {\n"
    "            const parts = [];\n"
    "            if (Math.abs(l.px) > 1e-6) parts.push({ t: 'dim', n: l.px, u: 'px' });\n"
    "            if (Math.abs(l.sz - 1) < 1e-6) parts.push({ t: 'sz' });\n"
    "            else if (Math.abs(l.sz) > 1e-6) parts.push({ t: 'mul', a: [{ t: 'num', n: l.sz }, { t: 'sz' }], paren: true });\n"
    "            if (parts.length === 1) return parts[0];\n"
    "            if (parts.length > 1) return { t: 'sum', a: parts };\n"
    "          }\n"
    "          return { t: 'sum', a: nd.a.map(_foldMinSz) };\n"
    "        }\n"
    "        if (nd.t === 'fn' && nd.fn === 'min') return { t: 'fn', fn: 'min', a: nd.a.map(_foldMinSz) };\n"
    "        if (nd.t === 'mul') return { t: 'mul', a: nd.a.map(_foldMinSz), paren: nd.paren };\n"
    "        return nd;\n"
    "      };\n"
    "      const _foldNestedSum = (expr) => {\n"
    "        if (expr.t === 'sum') return { t: 'sum', a: expr.a.map(_foldNestedSum) };\n"
    "        if (expr.t === 'fn') return { t: 'fn', fn: expr.fn, a: expr.a.map(a => _foldMinSz(a)) };\n"
    "        if (expr.t === 'mul') return { t: 'mul', a: expr.a.map(_foldNestedSum), paren: expr.paren };\n"
    "        return expr;\n"
    "      };\n"
    "      if (_isNestedC1 && typeof c0.basis === 'string' && !c0.fromNum && !c0.fromKw && !v0 && !v1 && _omIsPureLin(e0.expr) && _omIsPureLin(c1.expr) && _omIsPureLin(c1.basis.expr) && Math.abs(_omIsPureLin(c1.basis.expr).sz) > 1e-6) {\n"
    "        const _s0l = _omIsPureLin(e0.expr), _sc0 = _s0l.sz * (1 - p);\n"
    "        const _t0 = (Math.abs(_s0l.px) < 1e-6 && Math.abs(_sc0 - 1) < 1e-6) ? { t: 'sz' } : _omScale(e0.expr, 1 - p);\n"
    "        const _inner = (c1.basis.expr.t === 'sum') ? { t: 'sum', a: c1.basis.expr.a } : c1.basis.expr;\n"
    "        const _s1a = _omIsPureLin(c1.expr);\n"
    "        const _k1 = p * (_s1a ? _s1a.sz : 1);\n"
    "        const _t1 = (_s1a && Math.abs(_s1a.px) < 1e-6 && _inner.t === 'sum') ? { t: 'mul', a: [{ t: 'num', n: _k1 }, _inner], paren: true } : _omScale(e1.expr, p);\n"
    "        return _omFmtCS({ basis: s0, expr: { t: 'sum', a: [_t0, _t1] } });\n"
    "      }\n"
    "      if (_isNestedC1 && v0 && v0.u === '%' && _omBasisVal(e1.basis) && _omBasisVal(e1.basis).u === '%') {\n"
    "        const _eb = _omBasisVal(e1.basis);\n"
    "        const _l0 = _omIsPureLin(e0.expr), _il = _omIsPureLin(c1.basis.expr);\n"
    "        const _t0 = { t: 'mul', a: [{ t: 'num', n: (1 - p) * (v0.n / 100) * _l0.sz }, { t: 'sz' }], paren: true };\n"
    "        const _inSz = { t: 'mul', a: [{ t: 'num', n: (_eb.n / 100) * _il.sz }, { t: 'sz' }], paren: true };\n"
    "        const _rhs = _omSubstSz(c1.expr, _inSz);\n"
    "        const _t1 = { t: 'mul', a: [{ t: 'num', n: p }, _rhs], paren: true };\n"
    "        return _omFmtCS({ basis: '100%', expr: { t: 'sum', a: [_t0, _t1] } });\n"
    "      }\n"
    "      if (l0 && l1 && !(v0 && v0.u === '%' || v1 && v1.u === '%') && (!_keepNested || (Math.abs(l0.sz) < 1e-6 && Math.abs(l1.sz) < 1e-6))) {\n"
    "        const px = (1 - p) * l0.px + p * l1.px, sz = (1 - p) * l0.sz + p * l1.sz;\n"
    "        if (Math.abs(sz) < 1e-6) return `calc-size(${s0}, ${_omFmtN(px)}px)`;\n"
    "        const szPart = Math.abs(sz - 1) < 1e-6 ? 'size' : `(${_omFmtN(sz)} * size)`;\n"
    "        return `calc-size(${s0}, ${_omFmtN(px)}px + ${szPart})`;\n"
    "      }\n"
    "      if (l0 && l1 && (v0 && v0.u === '%' || v1 && v1.u === '%')) {\n"
    "        const aTerm = v0 && v0.u === '%' ? { t: 'mul', a: [{ t: 'num', n: (1 - p) * (v0.n / 100) * l0.sz }, { t: 'sz' }], paren: true } : _omScale(e0.expr, 1 - p);\n"
    "        const bTerm = v1 && v1.u === '%' ? _omSubstSz(_omScale(c1.expr, p), _omScale(c1.basis.expr, v1.n / 100)) : _omScale(c1.expr, p);\n"
    "        return _omFmtCS({ basis: '100%', expr: { t: 'sum', a: [aTerm, bTerm] } });\n"
    "      }\n"
    "      if (_isNestedC1 && !c0.fromNum && !l1) {\n"
    "        const _l0c = _omIsPureLin(e0.expr);\n"
    "        const _t0 = (_l0c && Math.abs(_l0c.sz) < 1e-6) ? { t: 'dim', n: _l0c.px * (1 - p), u: 'px' } : _omScale(e0.expr, 1 - p);\n"
    "        const _sub = _foldNestedSum(_omSubstSz(c1.expr, c1.basis.expr));\n"
    "        const _t1 = { t: 'mul', a: [{ t: 'num', n: p }, _sub], paren: true };\n"
    "        return _omFmtCS({ basis: s0, expr: { t: 'sum', a: [_t0, _t1] } });\n"
    "      }\n"
    "      return _omFmtCS({ basis: s0, expr: { t: 'sum', a: [_omScale(e0.expr, 1 - p), _omScale(e1.expr, p)] } });\n"
    "    };\n"
    "    ep.computedStyleMap = function() {\n"
    "      const el = this;\n"
    "      return {\n"
    "        get(prop) {\n"
    "          const pr = toKebab(String(prop || ''));\n"
    "          const DEFAULT_FONT_PX = 16;\n"
    "          const fp = (globalThis.getComputedStyle && parseFloat(globalThis.getComputedStyle(el).fontSize)) || DEFAULT_FONT_PX;\n"
    "          const trs = transMap.get(el) || [];\n"
    "          const tr = trs.find(t => t.prop === pr && t.dur > 0);\n"
    "          if (tr && SIZE_PROPS.has(pr)) {\n"
    "            const rawT = (tr.delay < 0) ? ((-tr.delay) / tr.dur) : 0;\n"
    "            if (rawT >= 0 && rawT < 1) {\n"
    "              const p = evalEasing(tr.easing, rawT);\n"
    "              const c0 = _omParseCS(tr.fromRaw || tr.from, fp), c1 = _omParseCS(tr.toRaw || tr.to, fp);\n"
    "              if (c0 && c1) { const s = _omInterpCS(c0, c1, p); return { toString(){ return s; } }; }\n"
    "            }\n"
    "          }\n"
    "          const rm = rawSizeMap.get(el);\n"
    "          const raw = (rm && rm.get(pr)) || (el.style && el.style.getPropertyValue(pr)) || '';\n"
    "          if (raw && String(raw).trim().toLowerCase().startsWith('calc-size(')) {\n"
    "            const cs = _omParseCS(raw, fp);\n"
    "            if (cs) { const s = _omFmtCS(cs); return { toString(){ return s; } }; }\n"
    "          }\n"
    "          const v = globalThis.getComputedStyle ? globalThis.getComputedStyle(el).getPropertyValue(pr) : '';\n"
    "          const m = String(v || '').trim().match(/^([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:e[+-]?\\d+)?)([a-z%]*)$/i);\n"
    "          if (m && globalThis.CSSUnitValue) return new globalThis.CSSUnitValue(parseFloat(m[1]), m[2] === '%' ? 'percent' : (m[2] || 'number'));\n"
    "          return { toString(){ return v; } };\n"
    "        }\n"
    "      };\n"
    "    };\n"
    "    ep.animate = function(keyframes, opts) {\n"
    "      const o = (typeof opts === 'number') ? { duration: opts } : (opts || {});\n"
    "      const dur = Number(o.duration || 0); const delay = Number(o.delay || 0); const easing = o.easing || 'linear';\n"
    "      const _normKfs = rk => {\n"
    "        if (Array.isArray(rk)) {\n"
    "          const kfs = rk.slice();\n"
    "          return kfs.map((kf, idx) => {\n"
    "            const pObj = {}; let off = (kf.offset !== undefined && kf.offset !== null) ? Number(kf.offset) : (kfs.length > 1 ? idx/(kfs.length-1) : 1);\n"
    "            for (const k of Object.keys(kf)) { if (k !== 'offset' && k !== 'easing' && k !== 'composite') pObj[toKebab(k)] = String(kf[k]); }\n"
    "            return { offset: off, easing: kf.easing || easing, composite: kf.composite || o.composite || 'replace', props: pObj };\n"
    "          }).sort((a,b)=>a.offset-b.offset);\n"
    "        }\n"
    "        if (rk && typeof rk === 'object') {\n"
    "          let maxLen = 0;\n"
    "          const entries = Object.keys(rk).filter(k => k !== 'offset' && k !== 'easing' && k !== 'composite').map(k => {\n"
    "            const arr = Array.isArray(rk[k]) ? rk[k] : [rk[k]];\n"
    "            if (arr.length > maxLen) maxLen = arr.length;\n"
    "            return [toKebab(k), arr];\n"
    "          });\n"
    "          const out = [];\n"
    "          for (let i = 0; i < maxLen; i++) {\n"
    "            const pObj = {};\n"
    "            for (const [kp, arr] of entries) { if (i < arr.length) pObj[kp] = String(arr[i]); }\n"
    "            const off = Array.isArray(rk.offset) && rk.offset[i] !== undefined ? Number(rk.offset[i]) : (maxLen > 1 ? i/(maxLen-1) : 1);\n"
    "            const eas = Array.isArray(rk.easing) && rk.easing[i] !== undefined ? rk.easing[i] : (rk.easing || easing);\n"
    "            const cmp = Array.isArray(rk.composite) && rk.composite[i] !== undefined ? rk.composite[i] : (rk.composite || o.composite || 'replace');\n"
    "            out.push({ offset: off, easing: eas, composite: cmp, props: pObj });\n"
    "          }\n"
    "          return out.sort((a,b)=>a.offset-b.offset);\n"
    "        }\n"
    "        return [];\n"
    "      };\n"
    "      const anim = { currentTime: 0, startTime: 0, playState: 'running', playbackRate: 1, id: o.id || '', finished: Promise.resolve(), ready: Promise.resolve(),\n"
    "        _dur: dur, _delay: delay, _easing: easing, _kfs: _normKfs(keyframes),\n"
    "        pause(){ this.playState='paused'; }, play(){ this.playState='running'; },\n"
    "        cancel(){ const a=animMap.get(this._el); if(a){ const i=a.indexOf(this); if(i>=0) a.splice(i,1); } this.playState='idle'; },\n"
    "        finish(){ this.currentTime = dur + delay; this.playState='finished'; },\n"
    "        effect: null,\n"
    "        _el: this };\n"
    "      anim.effect = { getTiming(){ return o; }, getComputedTiming(){ return { duration: dur, delay, fill: o.fill||'none' }; }, getKeyframes(){ return anim._kfs; }, setKeyframes(nk){ anim._kfs=_normKfs(nk); if(globalThis._gravityMarkNodeDirty) globalThis._gravityMarkNodeDirty(anim._el); } };\n"
    "      getArr(animMap, this).push(anim);\n"
    "      return anim;\n"
    "    };\n"
    "    const cssAnimMap = new WeakMap();\n"
    "    ep.getAnimations = function(){\n"
    "      const res = (animMap.get(this)||[]).slice();\n"
    "      const trs = transMap.get(this) || [];\n"
    "      for (const tr of trs) { if (tr.dur > 0 && tr._animObj) res.push(tr._animObj); }\n"
    "      if (this.isConnected && globalThis.getComputedStyle) {\n"
    "        const cs = globalThis.getComputedStyle(this);\n"
    "        const an = (cs.animationName || (this.style && this.style.animationName) || '').trim();\n"
    "        if (an && an !== 'none') {\n"
    "          let m = cssAnimMap.get(this); if (!m) { m = new Map(); cssAnimMap.set(this, m); }\n"
    "          for (const rawNm of an.split(',')) {\n"
    "            const nm = rawNm.trim(); if (!nm || nm === 'none') continue;\n"
    "            let ao = m.get(nm); if (!ao) { ao = { animationName: nm, playState: 'running', finished: Promise.resolve(), ready: Promise.resolve(), _el: this }; m.set(nm, ao); }\n"
    "            res.push(ao);\n"
    "          }\n"
    "        }\n"
    "      }\n"
    "      return res;\n"
    "    };\n"
    "    if (globalThis.Document && Document.prototype && !Document.prototype.getAnimations) {\n"
    "      Document.prototype.getAnimations = function() {\n"
    "        const out = [];\n"
    "        if (this.querySelectorAll) {\n"
    "          for (const node of this.querySelectorAll('*')) {\n"
    "            const ga = node.getAnimations ? node.getAnimations() : [];\n"
    "            for (const a of ga) out.push(a);\n"
    "          }\n"
    "        }\n"
    "        return out;\n"
    "      };\n"
    "    }\n"
    "    let _inPreClassSnap = false, _trScanVer = -1, _trScanAdopted = -1, _trInDoc = false;\n"
    "    globalThis._gravityPreClassSnap = el => {\n"
    "      if (!el || !el.isConnected || !globalThis.getComputedStyle) return false;\n"
    "      if (snapMap.has(el)) return true;\n"
    "      let hasTr = !!(el.style && el.style.getPropertyValue('transition'));\n"
    "      if (!hasTr) {\n"
    "        const curVer = globalThis._gravityStyleTextVer;\n"
    "        const curAd = (document && document.adoptedStyleSheets) ? document.adoptedStyleSheets.length : 0;\n"
    "        if (curVer !== _trScanVer || curAd !== _trScanAdopted) {\n"
    "          _trInDoc = false;\n"
    "          if (document && document.querySelectorAll) {\n"
    "            for (const st of document.querySelectorAll('style')) {\n"
    "              if ((st.textContent || '').indexOf('transition') >= 0) { _trInDoc = true; break; }\n"
    "            }\n"
    "          }\n"
    "          if (!_trInDoc && document && document.adoptedStyleSheets) {\n"
    "            for (const sh of document.adoptedStyleSheets) {\n"
    "              if (sh && sh._css && sh._css.indexOf('transition') >= 0) { _trInDoc = true; break; }\n"
    "            }\n"
    "          }\n"
    "          _trScanVer = curVer; _trScanAdopted = curAd;\n"
    "        }\n"
    "        hasTr = _trInDoc;\n"
    "      }\n"
    "      if (hasTr) { _inPreClassSnap = true; try { globalThis.getComputedStyle(el).getPropertyValue('transition-duration'); } finally { _inPreClassSnap = false; } }\n"
    "      return snapMap.has(el);\n"
    "    };\n"
    "    globalThis._gravityPostClassSnap = el => {\n"
    "      if (!el || !el.isConnected || !snapMap.has(el) || !globalThis.getComputedStyle) return;\n"
    "      globalThis.getComputedStyle(el).getPropertyValue('transition-duration');\n"
    "    };\n"
    "    globalThis._gravityHasAnimOverlay = el => !!(animMap.get(el)?.length || transMap.get(el)?.length);\n"
    "    globalThis._gravityOverlayCS = (el, map, keys) => {\n"
    "      const prevSnap = snapMap.get(el); const prevKw = kwSnapMap.get(el);\n"
    "      const trStyleNone = (el.style && el.style.getPropertyValue('transition') === 'none') || map.get('transition-duration') === '0s';\n"
    "      const _needKwCap = _inPreClassSnap || !!prevSnap || transMap.has(el) || animMap.has(el) || parseTimeMs(map.get('transition-duration') || '0s') > 0 || (el.style && !!(el.style.getPropertyValue('transition') || el.style.getPropertyValue('transition-duration') || (el.style.getPropertyValue('animation-name') && el.style.getPropertyValue('animation-name') !== 'none'))) || (map.get('animation-name') && map.get('animation-name') !== 'none');\n"
    "      const curKw = _needKwCap ? captureSizeKws(el) : null;\n"
    "      if (trStyleNone && !_inPreClassSnap) { transMap.delete(el); snapMap.delete(el); kwSnapMap.delete(el); }\n"
    "      else if (_inPreClassSnap || transMap.has(el) || parseTimeMs(map.get('transition-duration') || '0s') > 0 || (el.style && (el.style.getPropertyValue('transition') || el.style.getPropertyValue('transition-duration')))) {\n"
    "        snapMap.set(el, new Map(map)); if (curKw) kwSnapMap.set(el, curKw);\n"
    "      }\n"
    "      const setOut = (k, v) => { if (!map.has(k)) keys.push(k); map.set(k, v); };\n"
    "      if (prevSnap && !trStyleNone) {\n"
    "        const tdMs = parseTimeMs(map.get('transition-duration') || prevSnap.get('transition-duration') || '0s');\n"
    "        const tpRaw = String(map.get('transition-property') || prevSnap.get('transition-property') || 'all').trim();\n"
    "        if (tdMs > 0 && tpRaw && tpRaw !== 'none') {\n"
    "          const delMs = parseTimeMs(map.get('transition-delay') || prevSnap.get('transition-delay') || '0s');\n"
    "          const easeStr = map.get('transition-timing-function') || prevSnap.get('transition-timing-function') || 'ease';\n"
    "          const SH_MAP = { margin:['margin-top','margin-right','margin-bottom','margin-left'], padding:['padding-top','padding-right','padding-bottom','padding-left'], inset:['top','right','bottom','left'], 'border-width':['border-top-width','border-right-width','border-bottom-width','border-left-width'], 'border-color':['border-top-color','border-right-color','border-bottom-color','border-left-color'] };\n"
    "          let candProps = [];\n"
    "          if (tpRaw === 'all') { for (const k of map.keys()) candProps.push(k); }\n"
    "          else { for (const tok of tpRaw.split(',')) { const p = tok.trim(); if (SH_MAP[p]) candProps.push(...SH_MAP[p]); else if (p) candProps.push(p); } }\n"
    "          const curTrs = getArr(transMap, el);\n"
    "          const allowDisc = (map.get('transition-behavior') === 'allow-discrete' || (el.style && el.style.getPropertyValue('transition-behavior') === 'allow-discrete'));\n"
    "          for (const cp of candProps) {\n"
    "            if (cp.startsWith('transition') || cp.startsWith('animation')) continue;\n"
    "            const hadPrev = prevSnap.has(cp);\n"
    "            const pv = normKfVal(cp, hadPrev ? prevSnap.get(cp) : ''); const nv = normKfVal(cp, map.get(cp));\n"
    "            if (!nv || (!pv && !(cp.startsWith('--') && allowDisc)) || pv === nv) continue;\n"
    "            const isPairDim = (a, b) => { const pa=String(a).trim().split(/\\s+/), pb=String(b).trim().split(/\\s+/); const ax=(pa.length===1&&cp==='border-spacing')?[pa[0],pa[0]]:pa, bx=(pb.length===1&&cp==='border-spacing')?[pb[0],pb[0]]:pb; return ax.length>1 && ax.length===bx.length && ax.every((x,i)=>!!parseDimVal(x)&&!!parseDimVal(bx[i])); };\n"
    "            const isNumOrCol = !!(parseColorVal(pv) && parseColorVal(nv)) || !!(parseDimVal(pv) && parseDimVal(nv)) || isPairDim(pv, nv) || (_isGridTrackProp(cp) && _canInterpTrackLists(pv, nv));\n"
    "            if (!isNumOrCol && !allowDisc) continue;\n"
    "            if (!curTrs.some(t => t.prop === cp && (t.to === nv || (SIZE_PROPS.has(cp) && (parseSizeBasis(t.toRaw).calcSize || parseSizeBasis(t.fromRaw).calcSize) && t.from === pv)))) {\n"
    "              const idx = curTrs.findIndex(t => t.prop === cp);\n"
    "              const anyOldTainted = curTrs.some(t => t.prop.startsWith('--') && t.fromTainted);\n"
    "              const fromTainted = cp.startsWith('--') && (pv === '' || prevSnap.get('background-image') === 'none' || anyOldTainted);\n"
    "              const fromKw = (prevKw && prevKw.has(cp)) ? prevKw.get(cp) : '';\n"
    "              const _rmCp = SIZE_PROPS.has(cp) ? rawSizeMap.get(el) : null;\n"
    "              const toKw = (curKw && curKw.has(cp)) ? curKw.get(cp) : ((_rmCp && _rmCp.get(cp)) || '');\n"
    "              const rec = { prop: cp, from: pv, fromRaw: fromKw, to: nv, toRaw: toKw, dur: tdMs, delay: delMs, easing: easeStr, startTime: globalThis.performance.now(), fromTainted, _animObj: idx>=0 ? curTrs[idx]._animObj : { transitionProperty: cp, playState: 'running', finished: Promise.resolve(), ready: Promise.resolve(), _el: el } };\n"
    "              if (idx >= 0) curTrs[idx] = rec; else curTrs.push(rec);\n"
    "            }\n"
    "          }\n"
    "        }\n"
    "      }\n"
    "      const trs = transMap.get(el);\n"
    "      const _nowTr = globalThis.performance.now();\n"
    "      if (trs) { for (const tr of trs) { if (!tr.dur || tr.prop === 'interpolate-size') continue; const rawT = (tr.delay < 0) ? ((-tr.delay) / tr.dur) : (Math.max(0, (_nowTr - (tr.startTime !== undefined ? tr.startTime : _nowTr)) - tr.delay) / tr.dur); if (rawT >= 0 && rawT < 1) { const p = evalEasing(tr.easing, rawT); const compTo = map.has(tr.prop)?map.get(tr.prop):''; const tb = parseSizeBasis(tr.to); const _toIsPctPx = (String(tr.to).indexOf('%') >= 0 && parseDimVal(compTo)?.unit === 'px'); const toV = (!tr.to || isKw(tr.to) || tb.kind==='kw' || tb.calcSize || _toIsPctPx || _isInfCalc(tr.to)) ? compTo : (parseColorVal(compTo)&&!parseColorVal(tr.to)?compTo:tr.to); const _trAllowKw = (map.get('interpolate-size') === 'allow-keywords'); const _isCompSzTr = COMP_SIZE_PROPS.has(tr.prop); const _af0 = _isCompSzTr ? _parseAffineSize(tr.fromRaw || tr.from, el, tr.prop) : null; const _af1 = _isCompSzTr ? _parseAffineSize(tr.toRaw || ((curKw && curKw.has(tr.prop)) ? curKw.get(tr.prop) : '') || toV, el, tr.prop) : null; if (_isCompSzTr && _af0 && _af1 && (_af0.basis !== 'any' || _af1.basis !== 'any')) { const _okB = (_af0.basis === _af1.basis) || (_af0.basis === 'any') || (_af1.basis === 'any'); const _afHasC = !!(_af0.fromCalc || _af1.fromCalc); if (!_okB || ((_af0.kwOnly || _af1.kwOnly) && !_afHasC && !_trAllowKw)) { const _trAllowD = (map.get('transition-behavior') === 'allow-discrete' || (el.style && el.style.getPropertyValue('transition-behavior') === 'allow-discrete')); if (_trAllowD) setOut(tr.prop, p < 0.5 ? tr.from : toV); else continue; } else { setOut(tr.prop, _interpAffineSize(_af0, _af1, p, _trAllowKw, el, tr.prop)); } } else if (tr.prop === 'overlay') { const ovKeepAuto = (tr.from === 'auto' && p < 1) || (toV === 'auto' && p > 0); setOut(tr.prop, ovKeepAuto ? 'auto' : 'none'); } else if (_isGridTrackProp(tr.prop) && tr.fromRaw && tr.toRaw && (tr.fromRaw.indexOf('repeat(') >= 0 || tr.toRaw.indexOf('repeat(') >= 0) && !_canInterpTrackLists(tr.fromRaw, tr.toRaw)) { setOut(tr.prop, p < 0.5 ? tr.from : toV); } else if (!canInterpolateSize(el, tr.prop, tr.fromRaw||'', tr.toRaw||tr.to||'', map)) { const _trAllowD = (map.get('transition-behavior') === 'allow-discrete' || (el.style && el.style.getPropertyValue('transition-behavior') === 'allow-discrete')); if (_trAllowD) setOut(tr.prop, p < 0.5 ? tr.from : toV); else continue; } else { const outVal = interpVal(tr.prop, tr.from, toV, p); setOut(tr.prop, outVal); if (tr.prop === 'line-height') { const curLh = parseFloat(outVal), endLh = parseFloat(compTo); if (curLh > 0 && endLh > 0 && Math.abs(curLh - endLh) > 1e-4) { let rawCssTxt = (el.style && el.style.cssText) || ''; if (el.ownerDocument && el.ownerDocument.querySelectorAll) { for (const stEl of el.ownerDocument.querySelectorAll('style')) rawCssTxt += '\\n' + (stEl.textContent || ''); } for (const lp of ['width','height','min-width','min-height','max-width','max-height']) { const reLh = new RegExp('(?:^|[;{\\\\s])' + lp + '\\\\s*:\\\\s*(-?\\\\d*(?:\\\\.\\\\d+)?)\\\\s*lh\\\\b', 'i'); const lm = rawCssTxt.match(reLh); if (lm) { const mul = parseFloat(lm[1]); if (Number.isFinite(mul)) setOut(lp, (mul * curLh) + 'px'); } } } } } if (tr.prop.startsWith('--') && p < 0.5 && (tr.from === '' || tr.fromTainted) && map.get('background-image') && map.get('background-image') !== 'none') { setOut('background-image', 'none'); } } } }\n"
    "      const applyStopList = (stopList, easeFn, rawT, isCssKf) => {\n"
    "        if (!stopList || !stopList.length) return;\n"
    "        let eff = stopList;\n"
    "        if (eff[0].offset > 0) eff = [{ offset: 0, easing: easeFn, composite: 'replace', props: {} }, ...eff];\n"
    "        if (eff[eff.length - 1].offset < 1) eff = [...eff, { offset: 1, easing: easeFn, composite: 'replace', props: {} }];\n"
    "        let si0 = 0, si1 = eff.length - 1;\n"
    "        for (let si = 0; si < eff.length - 1; si++) {\n"
    "          if (rawT >= eff[si].offset && rawT <= eff[si+1].offset) { si0 = si; si1 = si + 1; break; }\n"
    "        }\n"
    "        const fStop = eff[si0], tStop = eff[si1];\n"
    "        const span = tStop.offset - fStop.offset;\n"
    "        const segRaw = (si0 === si1 || span <= 0) ? 0 : Math.max(0, Math.min(1, (rawT - fStop.offset) / span));\n"
    "        const p = evalEasing(fStop.easing || easeFn, segRaw);\n"
    "        const allP = new Set([...Object.keys(fStop.props), ...Object.keys(tStop.props)]);\n"
    "        const defComp = (el.style && el.style.getPropertyValue('animation-composition')) || map.get('animation-composition') || 'replace';\n"
    "        const baseInterpSize = map.get('interpolate-size') || 'numeric-only';\n"
    "        for (const pr of allP) {\n"
    "          if (pr === 'interpolate-size') continue;\n"
    "          const has0 = (pr in fStop.props); const has1 = (pr in tStop.props);\n"
    "          if (isCssKf && pr.startsWith('--') && map.has(pr)) {\n"
    "            const _r0 = has0 ? String(fStop.props[pr]) : '';\n"
    "            const _r1 = has1 ? String(tStop.props[pr]) : '';\n"
    "            const _hasRnd = /\\brandom(?:-item)?\\s*\\(/i.test(_r0) || /\\brandom(?:-item)?\\s*\\(/i.test(_r1);\n"
    "            let _regCss = false;\n"
    "            if (_hasRnd && defComp === 'replace' && el.ownerDocument && el.ownerDocument.querySelectorAll) {\n"
    "              for (const _st of el.ownerDocument.querySelectorAll('style')) {\n"
    "                if ((_st.textContent || '').indexOf('@property ' + pr) >= 0) { _regCss = true; break; }\n"
    "              }\n"
    "            }\n"
    "            if (!_regCss) continue;\n"
    "          }\n"
    "          const under = map.has(pr) ? map.get(pr) : '';\n"
    "          if (has0 && fStop.props[pr] && /(?:attr|var|if|inherit|ident)\\(/.test(String(fStop.props[pr]))) continue;\n"
    "          if (has1 && tStop.props[pr] && /(?:attr|var|if|inherit|ident)\\(/.test(String(tStop.props[pr]))) continue;\n"
    "          const raw0 = has0 ? fStop.props[pr] : under;\n"
    "          const raw1 = has1 ? tStop.props[pr] : under;\n"
    "          const cmp0 = (!has0 && !under) ? 'auto' : raw0; const cmp1 = (!has1 && !under) ? 'auto' : raw1;\n"
    "          let v0 = raw0, v1 = raw1;\n"
    "          if (isKw(v0)) v0 = resolveKw(el, pr, v0, under);\n"
    "          if (isKw(v1)) v1 = resolveKw(el, pr, v1, under);\n"
    "          const c0 = (has0 && fStop.composite) ? fStop.composite : defComp;\n"
    "          const c1 = (has1 && tStop.composite) ? tStop.composite : defComp;\n"
    "          if (pr === 'overlay') {\n"
    "            if (!(el.matches && (el.matches(':popover-open') || el.matches(':modal')))) continue;\n"
    "            const ovKeepAuto = (v0 === 'auto' && p < 1) || (v1 === 'auto' && p > 0);\n"
    "            setOut(pr, ovKeepAuto ? 'auto' : 'none');\n"
    "          } else {\n"
    "            const _isSzPr = SIZE_PROPS.has(pr);\n"
    "            const _kwU = _isSzPr ? ((curKw && curKw.has(pr)) ? curKw.get(pr) : '') : '';\n"
    "            const _rmU = _isSzPr ? rawSizeMap.get(el) : null;\n"
    "            const _rawU = _kwU || (_rmU && _rmU.get(pr)) || under;\n"
    "            if (COMP_SIZE_PROPS.has(pr)) {\n"
    "              let _aU = _parseAffineSize(_rawU, el, pr);\n"
    "              let _a0 = _parseAffineSize(has0 ? raw0 : _rawU, el, pr);\n"
    "              let _a1 = _parseAffineSize(has1 ? raw1 : _rawU, el, pr);\n"
    "              if (_a0 && _a1 && (_a0.basis !== 'any' || _a1.basis !== 'any' || (_aU && _aU.basis !== 'any' && (c0 === 'add' || c0 === 'accumulate' || c1 === 'add' || c1 === 'accumulate')))) {\n"
    "                if (has0 && (c0 === 'add' || c0 === 'accumulate') && _aU) _a0 = _composeAffineSize(_aU, _a0);\n"
    "                if (has1 && (c1 === 'add' || c1 === 'accumulate') && _aU) _a1 = _composeAffineSize(_aU, _a1);\n"
    "                setOut(pr, _interpAffineSize(_a0, _a1, p, baseInterpSize === 'allow-keywords', el, pr));\n"
    "                continue;\n"
    "              }\n"
    "            }\n"
    "            const _bU = _isSzPr ? parseSizeBasis(_kwU || under) : null;\n"
    "            const _effR0 = has0 ? raw0 : (_kwU || raw0);\n"
    "            const _effR1 = has1 ? raw1 : (_kwU || raw1);\n"
    "            const _bR0 = _isSzPr ? parseSizeBasis(_effR0) : null;\n"
    "            const _bR1 = _isSzPr ? parseSizeBasis(_effR1) : null;\n"
    "            const _canAddSz = (bU, bK, kRaw) => !(bU.kind === 'kw' && bK.kind === 'kw') && !((kRaw === '' || kRaw === under) && bU.kind === 'kw');\n"
    "            if (_bR0 && _bR1 && (_bR0.calcSize || _bR1.calcSize)) { if (typeof v0 === 'string' && v0.indexOf('%') >= 0 && !_bR0.calcSize) v0 = resolveCssValDirect(el, pr, v0); if (typeof v1 === 'string' && v1.indexOf('%') >= 0 && !_bR1.calcSize) v1 = resolveCssValDirect(el, pr, v1); }\n"
    "            v0 = resolveCssValDirect(el, pr, v0, pr.startsWith('font-') ? (map.get('font-size') || '') : '');\n"
    "            v1 = resolveCssValDirect(el, pr, v1, pr.startsWith('font-') ? (map.get('font-size') || '') : '');\n"
    "            const _canComp = (p, u, v, bU, bK, kRaw) => _isGridTrackProp(p) ? (!!_parseTrackList(u) && !!_parseTrackList(v)) : ((_isSzPr && !_canAddSz(bU, bK, kRaw)) ? false : (!!parseCalcLin(u) && !!parseCalcLin(v)));\n"
    "            if (has0 && (c0 === 'add' || c0 === 'accumulate') && under && _canComp(pr, under, v0, _bU, _bR0, raw0)) v0 = composeVal(pr, under, v0);\n"
    "            if (has1 && (c1 === 'add' || c1 === 'accumulate') && under && _canComp(pr, under, v1, _bU, _bR1, raw1)) v1 = composeVal(pr, under, v1);\n"
    "            const _kwMix0 = _isSzPr && has0 && (c0 === 'add' || c0 === 'accumulate') && _bU.kind === 'kw' && _bR0.kind === 'kw';\n"
    "            const _kwMix1 = _isSzPr && has1 && (c1 === 'add' || c1 === 'accumulate') && _bU.kind === 'kw' && _bR1.kind === 'kw';\n"
    "            if (_kwMix0 || _kwMix1 || !canInterpolateSize(el, pr, _effR0, _effR1, { get: k => k === 'interpolate-size' ? baseInterpSize : map.get(k) })) {\n"
    "              setOut(pr, p < 0.5 ? v0 : v1);\n"
    "            } else {\n"
    "              setOut(pr, interpVal(pr, v0, v1, p));\n"
    "            }\n"
    "          }\n"
    "        }\n"
    "      };\n"
    "      const aname = (el.style ? el.style.getPropertyValue('animation-name') : '') || (map.get('animation-name') || '');\n"
    "      if (aname && aname !== 'none') {\n"
    "        const stops = findKeyframes(aname);\n"
    "        const dur = parseTimeMs((el.style ? el.style.getPropertyValue('animation-duration') : '') || map.get('animation-duration') || '0s');\n"
    "        const delay = parseTimeMs((el.style ? el.style.getPropertyValue('animation-delay') : '') || map.get('animation-delay') || '0s');\n"
    "        const ease = (el.style ? el.style.getPropertyValue('animation-timing-function') : '') || map.get('animation-timing-function') || 'ease';\n"
    "        if (stops && dur > 0) applyStopList(stops, ease, Math.max(0, Math.min(1, (-delay)/dur)), true);\n"
    "      }\n"
    "      const wa = animMap.get(el);\n"
    "      if (wa) {\n"
    "        for (const a of wa) {\n"
    "          if (!a._dur || a._kfs.length === 0) continue;\n"
    "          applyStopList(a._kfs, a._easing, Math.max(0, Math.min(1, (a.currentTime - a._delay)/a._dur)), false);\n"
    "        }\n"
    "      }\n"
    "    };\n"
        "  })();\n"
        "  Object.setPrototypeOf(globalThis.Attr, globalThis.Node); Object.setPrototypeOf(globalThis.CharacterData, globalThis.Node); Object.setPrototypeOf(globalThis.Text, globalThis.CharacterData); Object.setPrototypeOf(globalThis.CDATASection, globalThis.Text); Object.setPrototypeOf(globalThis.Comment, globalThis.CharacterData); Object.setPrototypeOf(globalThis.ProcessingInstruction, globalThis.CharacterData); Object.setPrototypeOf(globalThis.DocumentFragment, globalThis.Node); Object.setPrototypeOf(globalThis.DocumentType, globalThis.Node);\n"
        "  const NF = globalThis.NodeFilter;\n"
        "  const matchesShow = (n, w) => {\n"
        "    if ((w >>> 0) === 0xFFFFFFFF) return true;\n"
        "    const nt = n ? n.nodeType : 0;\n"
        "    return ((w >>> 0) & (1 << (nt - 1))) !== 0;\n"
        "  };\n"
        "  const callFilter = (st, n, w, f) => {\n"
        "    if (st._active) throw new DOMException('InvalidStateError','InvalidStateError');\n"
        "    if (!matchesShow(n, w)) return NF.FILTER_SKIP;\n"
        "    if (!f) return NF.FILTER_ACCEPT;\n"
        "    st._active = true;\n"
        "    try {\n"
        "      let r;\n"
        "      const fr = globalThis._gravityGetRealm(f); const TE = (fr && fr.TypeError) || TypeError;\n"
        "      if (globalThis._gravityIsRevokedProxy(f)) throw new TE('Filter is revoked Proxy');\n"
        "      if (typeof f === 'function') { r = f(n); }\n"
        "      else { const fn = f.acceptNode; if (globalThis._gravityIsRevokedProxy(fn) || typeof fn !== 'function') throw new TE('Filter has no acceptNode'); r = fn.call(f, n); }\n"
        "      return (Number(r) >>> 0) & 0xFFFF;\n"
        "    } finally { st._active = false; }\n"
        "  };\n"
        "  const insideRoot = (r, n) => { let c=n; while(c){ if(c===r) return true; c=c.parentNode; } return false; };\n"
        "  class TreeWalker {\n"
        "    constructor(root, what=0xFFFFFFFF, filter=null){ if(!root||!root.nodeType) throw new TypeError('TreeWalker root'); this.root=root; this.whatToShow=what>>>0; this.filter=filter||null; this._cur=root; this._active=false; }\n"
        "    get currentNode(){ return this._cur; }\n"
        "    set currentNode(v){ if(!v||typeof v!=='object'||!v.nodeType) throw new TypeError('currentNode must be Node'); this._cur=v; }\n"
        "    _tf(n){ return callFilter(this, n, this.whatToShow, this.filter); }\n"
        "    parentNode(){ let n=this._cur; while(n&&n!==this.root){ n=n.parentNode; if(n&&this._tf(n)===NF.FILTER_ACCEPT){ this._cur=n; return n; } } return null; }\n"
        "    _traverseChildren(first){ let n=first?this._cur.firstChild:this._cur.lastChild; while(n){ const r=this._tf(n); if(r===NF.FILTER_ACCEPT){ this._cur=n; return n; } if(r===NF.FILTER_SKIP){ const c=first?n.firstChild:n.lastChild; if(c){ n=c; continue; } } while(n){ const sib=first?n.nextSibling:n.previousSibling; if(sib){ n=sib; break; } const p=n.parentNode; if(!p||p===this.root||p===this._cur){ n=null; break; } n=p; } } return null; }\n"
        "    firstChild(){ return this._traverseChildren(true); }\n"
        "    lastChild(){ return this._traverseChildren(false); }\n"
        "    _traverseSiblings(next){ let n=this._cur; if(n===this.root) return null; while(true){ let sib=next?n.nextSibling:n.previousSibling; while(sib){ n=sib; const r=this._tf(n); if(r===NF.FILTER_ACCEPT){ this._cur=n; return n; } sib=next?n.firstChild:n.lastChild; if(r===NF.FILTER_REJECT||!sib) sib=next?n.nextSibling:n.previousSibling; } n=n.parentNode; if(!n||n===this.root) return null; if(this._tf(n)===NF.FILTER_ACCEPT) return null; } }\n"
        "    nextSibling(){ return this._traverseSiblings(true); }\n"
        "    previousSibling(){ return this._traverseSiblings(false); }\n"
        "    previousNode(){ let n=this._cur; while(n!==this.root){ let sib=n.previousSibling; while(sib){ n=sib; let r=this._tf(n); while(r!==NF.FILTER_REJECT&&n.lastChild){ n=n.lastChild; r=this._tf(n); } if(r===NF.FILTER_ACCEPT){ this._cur=n; return n; } sib=n.previousSibling; } if(n===this.root||!n.parentNode) return null; n=n.parentNode; if(this._tf(n)===NF.FILTER_ACCEPT){ this._cur=n; return n; } } return null; }\n"
        "    nextNode(){ let n=this._cur; let r=NF.FILTER_ACCEPT; while(true){ while(r!==NF.FILTER_REJECT&&n.firstChild){ n=n.firstChild; r=this._tf(n); if(r===NF.FILTER_ACCEPT){ this._cur=n; return n; } } let tmp=n; while(tmp){ if(tmp===this.root){ tmp=null; break; } if(tmp.nextSibling){ n=tmp.nextSibling; break; } tmp=tmp.parentNode; } if(!tmp) return null; r=this._tf(n); if(r===NF.FILTER_ACCEPT){ this._cur=n; return n; } } }\n"
        "  }\n"
        "  Object.defineProperty(TreeWalker.prototype, Symbol.toStringTag, { value: 'TreeWalker', configurable: true });\n";
    static constexpr std::string_view kBootDomTraversalPart2Js =
        "  const activeNIs = [];\n"
        "  const isIncDescNI = (anc, n) => { let c=n; while(c){ if(c===anc) return true; c=c.parentNode; } return false; };\n"
        "  const retargetNIState = (root, node, st) => {\n"
        "    if (!root || root === node || !isIncDescNI(root, node) || !isIncDescNI(node, st.ref)) return;\n"
        "    if (st.before) {\n"
        "      let nxt = node;\n"
        "      while (nxt === node || isIncDescNI(node, nxt)) {\n"
        "        if (nxt.firstChild && nxt !== node) nxt = nxt.firstChild;\n"
        "        else { let c = nxt; let moved = false; while (c && c !== root) { if (c.nextSibling) { nxt = c.nextSibling; moved = true; break; } c = c.parentNode; } if (!moved) { nxt = null; break; } }\n"
        "      }\n"
        "      if (nxt) { st.ref = nxt; return; }\n"
        "    }\n"
        "    let p = node.previousSibling; if (p) { while (p.lastChild) p = p.lastChild; st.ref = p; } else { st.ref = node.parentNode || root; }\n"
        "    st.before = false;\n"
        "  };\n"
        "  globalThis._gravityOnNodeMove = node => {\n"
        "    for (const ni of activeNIs) {\n"
        "      if (ni._cand) { retargetNIState(ni.root, node, ni._cand); }\n"
        "      const base = { ref: ni.referenceNode, before: ni.pointerBeforeReferenceNode };\n"
        "      retargetNIState(ni.root, node, base);\n"
        "      ni.referenceNode = base.ref; ni.pointerBeforeReferenceNode = base.before;\n"
        "    }\n"
        "  };\n"
        "  class NodeIterator {\n"
        "    constructor(root, what=0xFFFFFFFF, filter=null){ if(!root||!root.nodeType) throw new TypeError('NodeIterator root'); this.root=root; this.whatToShow=what>>>0; this.filter=filter||null; this.referenceNode=root; this.pointerBeforeReferenceNode=true; this._active=false; this._cand=null; activeNIs.push(this); globalThis._gravityHasNIs=true; }\n"
        "    _tf(n, bef){ this._cand={ref:n, before:bef}; try{ return callFilter(this, n, this.whatToShow, this.filter); } finally { } }\n"
        "    _pre(n){ if(!n) return null; if(n.firstChild) return n.firstChild; let c=n; while(c&&c!==this.root){ if(c.nextSibling) return c.nextSibling; c=c.parentNode; } return null; }\n"
        "    _prev(n){ if(!n||n===this.root) return null; if(n.previousSibling){ let c=n.previousSibling; while(c.lastChild) c=c.lastChild; return c; } return n.parentNode; }\n"
        "    nextNode(){ let n=this.referenceNode; let bef=this.pointerBeforeReferenceNode; while(true){ if(bef){ bef=false; } else { n=this._pre(n); if(!n){ this._cand=null; return null; } } const r=this._tf(n, false); const cand=this._cand; this._cand=null; if(r===NF.FILTER_ACCEPT){ this.referenceNode=cand.ref; this.pointerBeforeReferenceNode=cand.before; return n; } n=cand.ref; bef=cand.before; } }\n"
        "    previousNode(){ let n=this.referenceNode; let bef=this.pointerBeforeReferenceNode; while(true){ if(!bef){ bef=true; } else { n=this._prev(n); if(!n){ this._cand=null; return null; } } const r=this._tf(n, true); const cand=this._cand; this._cand=null; if(r===NF.FILTER_ACCEPT){ this.referenceNode=cand.ref; this.pointerBeforeReferenceNode=cand.before; return n; } n=cand.ref; bef=cand.before; } }\n"
        "    detach(){ const i=activeNIs.indexOf(this); if(i>=0) activeNIs.splice(i,1); }\n"
        "  }\n"
        "  Object.defineProperty(NodeIterator.prototype, Symbol.toStringTag, { value: 'NodeIterator', configurable: true });\n"
        "  globalThis.TreeWalker = TreeWalker; globalThis.NodeIterator = NodeIterator;\n"
        "  document.createTreeWalker = (r, w=0xFFFFFFFF, f=null) => new TreeWalker(r, w, f);\n"
        "  document.createNodeIterator = (r, w=0xFFFFFFFF, f=null) => new NodeIterator(r, w, f);\n"
        "  ddProto.createTreeWalker = document.createTreeWalker;\n"
        "  ddProto.createNodeIterator = document.createNodeIterator;\n"
        "  for (const k of Reflect.ownKeys(ddProto)) { if (!(k in globalThis.Document.prototype)) { const d = Object.getOwnPropertyDescriptor(ddProto, k); if (d) Object.defineProperty(globalThis.Document.prototype, k, d); } }\n"
        "  if (globalThis._gravityDtlProp) {\n"
        "    if (globalThis.HTMLOutputElement) Object.defineProperty(globalThis.HTMLOutputElement.prototype, 'htmlFor', globalThis._gravityDtlProp('output', 'for'));\n"
        "    if (globalThis.HTMLIFrameElement) Object.defineProperty(globalThis.HTMLIFrameElement.prototype, 'sandbox', globalThis._gravityDtlProp('iframe', 'sandbox'));\n"
        "    if (globalThis.HTMLLinkElement) Object.defineProperty(globalThis.HTMLLinkElement.prototype, 'sizes', globalThis._gravityDtlProp('link', 'sizes'));\n"
        "  }\n"
        "  const ehAlias = { webkitanimationstart:'webkitAnimationStart', webkitanimationend:'webkitAnimationEnd', webkitanimationiteration:'webkitAnimationIteration', webkittransitionend:'webkitTransitionEnd' };\n"
        "  const winEHStore = Object.create(null);\n"
        "  const elemEHStore = new WeakMap();\n"
        "  const defEH = (obj, evName, targetWin=false) => {\n"
        "    const prop = 'on' + evName;\n"
        "    const alias = ehAlias[evName] || null;\n"
        "    Object.defineProperty(obj, prop, {\n"
        "      get(){ if(targetWin){ if(this!==globalThis&&this.ownerDocument!==globalThis.document) return null; const e=winEHStore[prop]; return e?e.fn:null; } const m=elemEHStore.get(this); return (m&&m[prop])?m[prop].fn:null; },\n"
        "      set(fn){ const v=(typeof fn==='function')?fn:null; if(targetWin){ if(this!==globalThis&&this.ownerDocument!==globalThis.document) return; const prev=winEHStore[prop]; if(evName!=='error'){ if(prev){ globalThis.removeEventListener(evName, prev.wrap); if(alias) globalThis.removeEventListener(alias, prev.wrap); } if(v){ const wrap = ev => v.call(globalThis, ev); winEHStore[prop]={fn:v, wrap}; globalThis.addEventListener(evName, wrap); if(alias) globalThis.addEventListener(alias, wrap); } else { delete winEHStore[prop]; } } else { if(v) winEHStore[prop]={fn:v, wrap:null}; else delete winEHStore[prop]; globalThis._gravityWinErrFn = v; } } else { let m=elemEHStore.get(this); if(!m){ m=Object.create(null); elemEHStore.set(this, m); } const prev=m[prop]; if(prev){ this.removeEventListener(evName, prev.wrap); if(alias) this.removeEventListener(alias, prev.wrap); } if(v){ const wrap = ev => v.call(this, ev); m[prop]={fn:v, wrap}; this.addEventListener(evName, wrap); if(alias) this.addEventListener(alias, wrap); } else { delete m[prop]; } } },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "  };\n"
        "  for (const wn of ['blur','error','focus','load','resize','scroll','afterprint','beforeprint','beforeunload','hashchange','languagechange','message','messageerror','offline','online','pagehide','pageshow','popstate','rejectionhandled','storage','unhandledrejection','unload']) {\n"
        "    defEH(globalThis, wn, true);\n"
        "    if (globalThis.HTMLBodyElement) defEH(globalThis.HTMLBodyElement.prototype, wn, true);\n"
        "    if (globalThis.HTMLFrameSetElement) defEH(globalThis.HTMLFrameSetElement.prototype, wn, true);\n"
        "  }\n"
        "  for (const en of ['blur','focus','focusin','focusout','click','dblclick','mousedown','mouseup','mousemove','mouseover','mouseout','keydown','keyup','keypress','input','change','submit','reset','toggle','scrollend','animationstart','animationend','animationiteration','transitionend','webkitanimationstart','webkitanimationend','webkitanimationiteration','webkittransitionend']) {\n"
        "    if (!(('on'+en) in globalThis)) defEH(globalThis, en, false);\n"
        "    if (globalThis.HTMLElement) defEH(globalThis.HTMLElement.prototype, en, false);\n"
        "    if (globalThis.SVGElement) defEH(globalThis.SVGElement.prototype, en, false);\n"
        "    if (en.startsWith('webkit')) defEH(globalThis.Document.prototype, en, false);\n"
        "  }\n"
        "  for (const nh of ['HTMLImageElement','HTMLObjectElement','HTMLOutputElement','HTMLFieldSetElement','HTMLFormElement','HTMLSelectElement','HTMLTextAreaElement','HTMLButtonElement']) {\n"
        "    if (globalThis[nh] && !('name' in globalThis[nh].prototype)) {\n"
        "      Object.defineProperty(globalThis[nh].prototype, 'name', { get(){ return this.getAttributeNS(null, 'name') || ''; }, set(v){ this.setAttributeNS(null, 'name', String(v)); }, configurable: true });\n"
        "    }\n"
        "  }\n"
        "  if (globalThis.HTMLElement) {\n"
        "    const hep = globalThis.HTMLElement.prototype;\n"
        "    for (const bp of ['inert','hidden','autofocus']) {\n"
        "      Object.defineProperty(hep, bp, { get(){ return this.hasAttributeNS(null, bp); }, set(v){ if(v) this.setAttributeNS(null, bp, ''); else this.removeAttributeNS(null, bp); }, configurable: true });\n"
        "    }\n"
        "    hep.attachInternals = function(){ const el=this; const _st=new Set(); const states={ get size(){ return _st.size; }, has(v){ return _st.has(String(v)); }, add(v){ const s=String(v); _st.add(s); if(globalThis._gravityCustomState) globalThis._gravityCustomState(el, s, 1); return this; }, delete(v){ const s=String(v); const r=_st.delete(s); if(r&&globalThis._gravityCustomState) globalThis._gravityCustomState(el, s, 0); return r; }, clear(){ _st.clear(); if(globalThis._gravityCustomState) globalThis._gravityCustomState(el, '', 2); }, values(){ return _st.values(); }, keys(){ return _st.keys(); }, entries(){ return _st.entries(); }, forEach(cb, ta){ _st.forEach((v)=>cb.call(ta,v,v,this)); }, [Symbol.iterator](){ return _st[Symbol.iterator](); } }; return { shadowRoot: null, states, get form(){ return globalThis._gravityGetFormOwner ? globalThis._gravityGetFormOwner(el) : null; }, setValidity(){}, checkValidity(){ return true; }, reportValidity(){ return true; } }; };\n"
        "    Object.defineProperty(hep, 'headingOffset', { get(){ const v=parseInt(this.getAttributeNS(null,'headingoffset'),10); return (Number.isFinite(v)&&v>=0)?Math.min(8,v):0; }, set(v){ const n=Number(v)|0; this.setAttributeNS(null, 'headingoffset', String(n<0?0:Math.min(8,n))); }, configurable: true });\n"
        "    Object.defineProperty(hep, 'headingReset', { get(){ return this.hasAttributeNS(null, 'headingreset'); }, set(v){ if(v) this.setAttributeNS(null, 'headingreset', ''); else this.removeAttributeNS(null, 'headingreset'); }, configurable: true });\n"
        "    for (const rn of ['dir','lang']) { Object.defineProperty(hep, rn, { get(){ return this.getAttributeNS(null, rn)||''; }, set(v){ this.setAttributeNS(null, rn, String(v)); }, configurable: true }); }\n"
        "    const _openPopovers = new Set();\n"
        "    Object.defineProperty(hep, 'popover', {\n"
        "      get(){ if(!this.hasAttributeNS(null,'popover')) return null; const v=String(this.getAttributeNS(null,'popover')||'').toLowerCase(); if(v==='manual') return 'manual'; if(v==='hint') return 'hint'; return 'auto'; },\n"
        "      set(v){ if(v===null||v===undefined) this.removeAttributeNS(null,'popover'); else this.setAttributeNS(null,'popover',String(v)); },\n"
        "      configurable: true\n"
        "    });\n"
        "    hep.showPopover = function(){\n"
        "      const pv=this.popover; if(pv===null) throw new DOMException('NotSupportedError','NotSupportedError');\n"
        "      if(!this.isConnected) throw new DOMException('InvalidStateError','InvalidStateError');\n"
        "      if(_openPopovers.has(this)) return;\n"
        "      if(pv==='auto'){ for(const op of Array.from(_openPopovers)){ if(op!==this && op.popover==='auto' && !(op.contains&&op.contains(this))) op.hidePopover(); } }\n"
        "      const bef = new globalThis.Event('beforetoggle', { bubbles: false, cancelable: true }); bef.oldState='closed'; bef.newState='open';\n"
        "      if(!this.dispatchEvent(bef) || !this.isConnected) return;\n"
        "      _openPopovers.add(this);\n"
        "      if(globalThis._gravityOnStyleSet) globalThis._gravityOnStyleSet(this, 'overlay', 'auto');\n"
        "      if(globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(this, true);\n"
        "      const tog = new globalThis.Event('toggle', { bubbles: false }); tog.oldState='closed'; tog.newState='open'; this.dispatchEvent(tog);\n"
        "    };\n"
        "    hep.hidePopover = function(){\n"
        "      if(this.popover===null) throw new DOMException('NotSupportedError','NotSupportedError');\n"
        "      if(!_openPopovers.has(this)) return;\n"
        "      _openPopovers.delete(this);\n"
        "      if(globalThis._gravityOnStyleSet) globalThis._gravityOnStyleSet(this, 'overlay', 'none');\n"
        "      if(globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(this, false);\n"
        "      const tog = new globalThis.Event('toggle', { bubbles: false }); tog.oldState='open'; tog.newState='closed'; this.dispatchEvent(tog);\n"
        "    };\n"
        "    hep.togglePopover = function(force){ if(force===true||(force===undefined&&!_openPopovers.has(this))){ this.showPopover(); return true; } this.hidePopover(); return false; };\n"
        "  }\n"
        "  if (globalThis.HTMLDetailsElement) {\n"
        "    Object.defineProperty(globalThis.HTMLDetailsElement.prototype, 'open', { get(){ return this.hasAttributeNS(null, 'open'); }, set(v){ if(v) this.setAttributeNS(null, 'open', ''); else this.removeAttributeNS(null, 'open'); }, configurable: true });\n"
        "  }\n"
        "  if (globalThis.HTMLCanvasElement) {\n"
        "    const cp = globalThis.HTMLCanvasElement.prototype;\n"
        "    const _getCanvasDim = (el, attr, defV) => { const s = el.getAttributeNS(null, attr); if (s === null) return defV; const m = /^\\s*(\\d+)/.exec(String(s)); if (!m) return defV; const n = Number(m[1]); return (Number.isSafeInteger(n) && n >= 0 && n <= 2147483647) ? n : defV; };\n"
        "    const _setCanvasDim = (el, attr, v, defV) => { const u = (Number(v) >>> 0); el.setAttributeNS(null, attr, String(u <= 2147483647 ? u : defV)); };\n"
        "    Object.defineProperty(cp, 'width', { get(){ return _getCanvasDim(this, 'width', 300); }, set(v){ _setCanvasDim(this, 'width', v, 300); }, configurable: true });\n"
        "    Object.defineProperty(cp, 'height', { get(){ return _getCanvasDim(this, 'height', 150); }, set(v){ _setCanvasDim(this, 'height', v, 150); }, configurable: true });\n"
        "  }\n"
        "  if (globalThis.HTMLSlotElement) {\n"
        "    Object.defineProperty(globalThis.HTMLSlotElement.prototype, 'name', { get(){ return this.getAttributeNS(null, 'name') || ''; }, set(v){ this.setAttributeNS(null, 'name', String(v)); }, configurable: true });\n"
        "    globalThis.HTMLSlotElement.prototype.assign = function(...nodes){ if(globalThis._gravitySlotAssign) globalThis._gravitySlotAssign(this, nodes); };\n"
        "  }\n"
        "  if (globalThis.HTMLLinkElement) {\n"
        "    const lp = globalThis.HTMLLinkElement.prototype;\n"
        "    for (const pr of ['rel','title']) Object.defineProperty(lp, pr, { get(){ return this.getAttributeNS(null, pr) || ''; }, set(v){ this.setAttributeNS(null, pr, String(v)); }, configurable: true });\n"
        "    Object.defineProperty(lp, 'href', { get(){ if(!this.hasAttributeNS(null,'href')) return ''; const raw=this.getAttributeNS(null,'href')||''; try{ const b=(this.ownerDocument&&this.ownerDocument.baseURI)||document.baseURI||'about:blank'; return new URL(raw, b).href; }catch(_){ return raw; } }, set(v){ this.setAttributeNS(null, 'href', String(v)); }, configurable: true });\n"
        "    const _maybeLoadLinkSheet = (node) => {\n"
        "      if (!node || node.nodeType !== 1) return;\n"
        "      if (node.tagName !== 'LINK' && !node.firstChild) return;\n"
        "      if (!node.isConnected) return;\n"
        "      const targets = [];\n"
        "      if (node.tagName === 'LINK') targets.push(node);\n"
        "      if (node.querySelectorAll) { for (const lk of node.querySelectorAll('link')) targets.push(lk); }\n"
        "      for (const lk of targets) {\n"
        "        const rel = String(lk.getAttributeNS ? lk.getAttributeNS(null, 'rel') : lk.rel || '').toLowerCase();\n"
        "        const href = lk.href || '';\n"
        "        if (rel !== 'stylesheet' || !href || lk._gravityLinkLoadedHref === href) continue;\n"
        "        lk._gravityLinkLoadedHref = href;\n"
        "        const od = lk.ownerDocument || document;\n"
        "        globalThis.fetch(href).then(r => (r && r.ok) ? r.text() : '').then(css => {\n"
        "          if (css && od) {\n"
        "            if (!od._dynLinkCssList) od._dynLinkCssList = [];\n"
        "            od._dynLinkCssList.push(css);\n"
        "            if (od._syncAdoptedSheets) od._syncAdoptedSheets();\n"
        "            if (od.fonts && od.fonts._scanCssText) {\n"
        "              od.fonts._scanCssText(css, href);\n"
        "              return od.fonts.ready;\n"
        "            }\n"
        "          }\n"
        "        }).then(() => {\n"
        "          const ev = new globalThis.Event('load');\n"
        "          lk.dispatchEvent(ev);\n"
        "          if (typeof lk.onload === 'function') lk.onload(ev);\n"
        "        }).catch(() => {});\n"
        "      }\n"
        "    };\n"
        "    const _epOrigApp = ep.appendChild;\n"
        "    if (typeof _epOrigApp === 'function') {\n"
        "      ep.appendChild = function(ch){ const r = _epOrigApp.apply(this, arguments); _maybeLoadLinkSheet(ch); return r; };\n"
        "    }\n"
        "    const _epOrigInsB = ep.insertBefore;\n"
        "    if (typeof _epOrigInsB === 'function') {\n"
        "      ep.insertBefore = function(ch, ref){ const r = _epOrigInsB.apply(this, arguments); _maybeLoadLinkSheet(ch); return r; };\n"
        "    }\n"
        "  }\n"
        "  if (globalThis.HTMLMetaElement) {\n"
        "    const mp = globalThis.HTMLMetaElement.prototype;\n"
        "    Object.defineProperty(mp, 'httpEquiv', { get(){ return this.getAttributeNS(null, 'http-equiv') || ''; }, set(v){ this.setAttributeNS(null, 'http-equiv', String(v)); }, configurable: true });\n"
        "    for (const pr of ['content','name']) Object.defineProperty(mp, pr, { get(){ return this.getAttributeNS(null, pr) || ''; }, set(v){ this.setAttributeNS(null, pr, String(v)); }, configurable: true });\n"
        "  }\n"
        "  if (globalThis.HTMLIFrameElement) {\n"
        "    const fp = globalThis.HTMLIFrameElement.prototype;\n"
        "    for (const pr of ['src','name','width','height']) Object.defineProperty(fp, pr, { get(){ return this.getAttributeNS(null, pr) || ''; }, set(v){ this.setAttributeNS(null, pr, String(v)); }, configurable: true });\n"
        "  }\n"
        "  if (globalThis.HTMLDialogElement) {\n"
        "    const _focusDialog = d => { const af = d.querySelector ? d.querySelector('[autofocus]') : null; if(af && af.focus) af.focus(); };\n"
        "    Object.defineProperty(globalThis.HTMLDialogElement.prototype, 'open', { get(){ return this.hasAttributeNS(null, 'open'); }, set(v){ if(v) this.setAttributeNS(null, 'open', ''); else this.removeAttributeNS(null, 'open'); }, configurable: true });\n"
        "    globalThis.HTMLDialogElement.prototype.show = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); this.setAttribute('open', ''); _focusDialog(this); };\n"
        "    globalThis.HTMLDialogElement.prototype.showModal = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, true); this.setAttribute('open', ''); _focusDialog(this); };\n"
        "    globalThis.HTMLDialogElement.prototype.close = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); this.removeAttribute('open'); };\n"
        "  }\n"
        "  if (globalThis.HTMLScriptElement) Object.defineProperty(globalThis.HTMLScriptElement.prototype, 'text', { get(){ return this.textContent; }, set(v){ this.textContent = v==null?'':String(v); }, configurable: true });\n"
        "  if (globalThis.HTMLOptionElement) {\n"
        "    const optSel = new WeakMap();\n"
        "    const findOptSelect = opt => { let p=opt.parentNode; if(p&&p.localName==='optgroup') p=p.parentNode; return (p&&p.localName==='select')?p:null; };\n"
        "    const selectOpts = sel => Array.from(sel.querySelectorAll('option'));\n"
        "    Object.defineProperty(globalThis.HTMLOptionElement.prototype, 'selected', {\n"
        "      get(){ const sel=findOptSelect(this); if(sel){ const opts=selectOpts(sel); if(optSel.has(sel)){ return optSel.get(sel)===this; } const exp=opts.find(o=>o.hasAttribute('selected')); if(exp) return exp===this; return opts[0]===this; } if(optSel.has(this)) return optSel.get(this); if(this._wasSelected!==undefined) return this._wasSelected; return this.hasAttribute('selected'); },\n"
        "      set(v){ const b=!!v; const sel=findOptSelect(this); if(sel){ if(b){ const opts=selectOpts(sel); for(const o of opts){ if(o!==this && globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(o, false); } optSel.set(sel, this); } else if(optSel.get(sel)===this) optSel.delete(sel); } optSel.set(this, b); if(globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(this, b); },\n"
        "      configurable: true\n"
        "    });\n"
        "    if (globalThis.HTMLSelectElement) {\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'options', { get(){ return this.querySelectorAll('option'); }, configurable: true });\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'length', { get(){ return this.options.length; }, configurable: true });\n"
        "      globalThis.HTMLSelectElement.prototype.item = function(i){ return this.options[i]||null; };\n"
        "      globalThis.HTMLSelectElement.prototype[Symbol.iterator] = function*(){ yield* this.options; };\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'selectedIndex', { get(){ const opts=selectOpts(this); for(let i=0;i<opts.length;i++) if(opts[i].selected) return i; return -1; }, set(idx){ const opts=selectOpts(this); const i=idx|0; for(let k=0;k<opts.length;k++){ if(globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(opts[k], k===i); } if(i>=0&&i<opts.length) optSel.set(this, opts[i]); else optSel.set(this, null); }, configurable: true });\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'selectedOptions', { get(){ const opts=selectOpts(this).filter(o=>o.selected); return Object.assign(opts, { item(i){ return this[i]||null; } }); }, configurable: true });\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'size', { get(){ const v = parseInt(this.getAttribute('size'), 10); return (v >= 0) ? v : 0; }, set(v){ const n = v|0; this.setAttribute('size', String(n > 0 ? n : 0)); }, configurable: true });\n"
        "    }\n"
        "  }\n"
        "  if (globalThis.HTMLFormElement) {\n"
        "    Object.defineProperty(globalThis.HTMLFormElement.prototype, 'elements', { get(){ const root=this.getRootNode?this.getRootNode():(this.ownerDocument||globalThis.document); const cands=(root&&root.querySelectorAll)?Array.from(root.querySelectorAll('button,fieldset,input,object,output,select,textarea')):[]; const out=cands.filter(e=>e.form===this); return Object.assign(out, { item(i){ return out[i]||null; }, namedItem(n){ for(const e of out){ if(e.id===n||e.getAttribute('name')===n) return e; } return null; } }); }, configurable: true });\n"
        "    globalThis.HTMLFormElement.prototype.checkValidity = function(){ for(const el of this.elements) if(el.checkValidity && !el.checkValidity()) return false; return true; };\n"
        "    globalThis.HTMLFormElement.prototype.reportValidity = globalThis.HTMLFormElement.prototype.checkValidity;\n"
        "    globalThis.HTMLFormElement.prototype[Symbol.iterator] = function*(){ yield* this.elements; };\n"
        "  }\n"
        "  for (const cn of ['HTMLSelectElement','HTMLTextAreaElement']) {\n"
        "    if (globalThis[cn]) {\n"
        "      Object.defineProperty(globalThis[cn].prototype, 'required', { get(){ return this.hasAttributeNS(null, 'required'); }, set(v){ if(v) this.setAttributeNS(null, 'required', ''); else this.removeAttributeNS(null, 'required'); }, configurable: true });\n"
        "      Object.defineProperty(globalThis[cn].prototype, 'validity', { get(){ const el=this; return { get valueMissing(){ return el.required && !(el.value && el.value.length>0); }, get valid(){ return !this.valueMissing; } }; }, configurable: true });\n"
        "      globalThis[cn].prototype.checkValidity = function(){ return this.validity.valid; };\n"
        "      globalThis[cn].prototype.reportValidity = globalThis[cn].prototype.checkValidity;\n"
        "    }\n"
        "  }\n"
        "  if (globalThis.HTMLInputElement) {\n"
        "    const _dirtyChk = new WeakMap(); const _chkVal = new WeakMap(); const _indetVal = new WeakMap();\n"
        "    const ip = globalThis.HTMLInputElement.prototype;\n"
        "    const _supportedValRangeTypes = new Set(['text','search','url','tel','password']);\n"
        "    const _valDesc = Object.getOwnPropertyDescriptor(ep, 'value') || Object.getOwnPropertyDescriptor(ip, 'value');\n"
        "    const _ctrlRawVal = new WeakMap();\n"
        "    const _installValueAndRangeApi = (proto, isTa) => {\n"
        "      const _scrollStore = new WeakMap();\n"
        "      for (const sp of ['scrollLeft','scrollTop']) {\n"
        "        Object.defineProperty(proto, sp, { get(){ return (_scrollStore.get(this)||{})[sp]||0; }, set(v){ const o=_scrollStore.get(this)||{}; o[sp]=Number(v)||0; _scrollStore.set(this, o); }, configurable: true });\n"
        "      }\n"
        "      Object.defineProperty(proto, 'value', {\n"
        "        get(){\n"
        "          if (_ctrlRawVal.has(this)) return _ctrlRawVal.get(this);\n"
        "          return _valDesc && _valDesc.get ? String(_valDesc.get.call(this) || '') : '';\n"
        "        },\n"
        "        set(v){\n"
        "          const prev = this.value;\n"
        "          const ns = String(v == null ? '' : v);\n"
        "          if (prev === ns) { _ctrlRawVal.set(this, ns); return; }\n"
        "          _ctrlRawVal.set(this, ns);\n"
        "          if (_valDesc && _valDesc.set) _valDesc.set.call(this, ns);\n"
        "          if (globalThis._gravityHasOpaqueRanges) globalThis._gravityUpdateOpaqueRanges(this, 0, prev.length, ns.length);\n"
        "        },\n"
        "        configurable: true\n"
        "      });\n"
        "      proto.createValueRange = function(start, end) {\n"
        "        if (arguments.length < 2) throw new TypeError('createValueRange requires 2 arguments');\n"
        "        if (!isTa && !_supportedValRangeTypes.has(this.type)) throw new DOMException('NotSupportedError', 'NotSupportedError');\n"
        "        const len = String(this.value || '').length;\n"
        "        const s = Number(start) >>> 0, e = Number(end) >>> 0;\n"
        "        if (s > len || e > len) throw new DOMException('IndexSizeError', 'IndexSizeError');\n"
        "        return globalThis._gravityRegisterOpaque(this, s, s > e ? s : e);\n"
        "      };\n"
        "      proto.setRangeText = function(rep, start, end, selMode='preserve') {\n"
        "        const oldVal = String(this.value || ''), len = oldVal.length;\n"
        "        const rs = String(rep == null ? '' : rep);\n"
        "        let st = (start === undefined) ? (this.selectionStart || 0) : (Number(start) >>> 0);\n"
        "        let en = (end === undefined) ? (this.selectionEnd || 0) : (Number(end) >>> 0);\n"
        "        if (st > len) st = len; if (en > len) en = len;\n"
        "        if (st > en) throw new DOMException('IndexSizeError', 'IndexSizeError');\n"
        "        const nextVal = oldVal.slice(0, st) + rs + oldVal.slice(en);\n"
        "        _ctrlRawVal.set(this, nextVal);\n"
        "        if (_valDesc && _valDesc.set) _valDesc.set.call(this, nextVal);\n"
        "        if (globalThis._gravityHasOpaqueRanges) globalThis._gravityUpdateOpaqueRanges(this, st, en - st, rs.length);\n"
        "        if (this.setSelectionRange) {\n"
        "          const m = String(selMode || 'preserve');\n"
        "          if (m === 'select') this.setSelectionRange(st, st + rs.length);\n"
        "          else if (m === 'start') this.setSelectionRange(st, st);\n"
        "          else if (m === 'end') this.setSelectionRange(st + rs.length, st + rs.length);\n"
        "        }\n"
        "      };\n"
        "    };\n"
        "    _installValueAndRangeApi(ip, false);\n"
        "    if (globalThis.HTMLTextAreaElement) _installValueAndRangeApi(globalThis.HTMLTextAreaElement.prototype, true);\n"
        "    Object.defineProperty(ip, 'type', { get(){ return String(this.getAttributeNS(null, 'type')||'text').toLowerCase(); }, set(v){ const prev=this.type; this.setAttributeNS(null, 'type', String(v)); if(String(v).toLowerCase()!==prev && globalThis._gravityDisconnectOpaqueRanges) globalThis._gravityDisconnectOpaqueRanges(this); }, configurable: true });\n"
        "    Object.defineProperty(ip, 'name', { get(){ return this.getAttributeNS(null, 'name')||''; }, set(v){ this.setAttributeNS(null, 'name', String(v)); }, configurable: true });\n"
        "    Object.defineProperty(ip, 'required', { get(){ return this.hasAttributeNS(null, 'required'); }, set(v){ if(v) this.setAttributeNS(null, 'required', ''); else this.removeAttributeNS(null, 'required'); }, configurable: true });\n"
        "    const _radioGroup = rad => { const nm = rad.getAttributeNS(null, 'name'); if (!nm) return [rad]; const root = rad.getRootNode ? rad.getRootNode() : (rad.ownerDocument || document); if (!root || !root.querySelectorAll) return [rad]; return Array.from(root.querySelectorAll('input')).filter(e => e.type === 'radio' && e.getAttributeNS(null, 'name') === nm && e.form === rad.form); };\n"
        "    Object.defineProperty(ip, 'validity', { get(){ const el=this; return { get valueMissing(){ const tp=el.type; if(tp==='radio'){ const grp=_radioGroup(el); const anyReq=grp.some(r=>r.required); const anyChk=grp.some(r=>r.checked); return anyReq && !anyChk; } if(tp==='checkbox') return el.required && !el.checked; return el.required && !el.value; }, get badInput(){ const tp=el.type; if(tp==='number'&&el.value!==''){ return !Number.isFinite(Number(el.value)); } return false; }, get rangeUnderflow(){ const tp=el.type; if((tp==='number'||tp==='range')&&el.value!==''){ const v=Number(el.value), mn=Number(el.getAttributeNS(null,'min')); if(el.hasAttributeNS(null,'min')&&Number.isFinite(v)&&Number.isFinite(mn)&&v<mn) return true; } return false; }, get rangeOverflow(){ const tp=el.type; if((tp==='number'||tp==='range')&&el.value!==''){ const v=Number(el.value), mx=Number(el.getAttributeNS(null,'max')); if(el.hasAttributeNS(null,'max')&&Number.isFinite(v)&&Number.isFinite(mx)&&v>mx) return true; } return false; }, get valid(){ return !this.valueMissing && !this.badInput && !this.rangeUnderflow && !this.rangeOverflow; } }; }, configurable: true });\n"
        "    ip.checkValidity = function(){ return this.validity.valid; };\n"
        "    ip.reportValidity = ip.checkValidity;\n"
        "    for (const cn of ['HTMLInputElement','HTMLTextAreaElement']) {\n"
        "      if (globalThis[cn]) {\n"
        "        Object.defineProperty(globalThis[cn].prototype, 'readOnly', { get(){ return this.hasAttributeNS(null, 'readonly'); }, set(v){ if(v) this.setAttributeNS(null, 'readonly', ''); else this.removeAttributeNS(null, 'readonly'); }, configurable: true });\n"
        "        Object.defineProperty(globalThis[cn].prototype, 'placeholder', { get(){ return this.getAttributeNS(null, 'placeholder')||''; }, set(v){ this.setAttributeNS(null, 'placeholder', String(v)); }, configurable: true });\n"
        "      }\n"
        "    }\n"
        "    for (const pr of ['min','max','step']) {\n"
        "      Object.defineProperty(ip, pr, { get(){ return this.getAttributeNS(null, pr)||''; }, set(v){ this.setAttributeNS(null, pr, String(v)); }, configurable: true });\n"
        "    }\n"
        "    Object.defineProperty(ip, 'defaultValue', { get(){ return this.getAttributeNS(null, 'value')||''; }, set(v){ this.setAttributeNS(null, 'value', String(v)); }, configurable: true });\n"
        "    Object.defineProperty(ip, 'defaultChecked', { get(){ return this.hasAttribute('checked'); }, set(v){ if(v) this.setAttribute('checked', ''); else this.removeAttribute('checked'); }, configurable: true });\n"
        "    Object.defineProperty(ip, 'indeterminate', { get(){ return !!_indetVal.get(this); }, set(v){ const b=!!v; _indetVal.set(this, b); if(globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(this, b); }, configurable: true });\n"
        "    const _selStore = new WeakMap();\n"
        "    const _getSel = el => { let s=_selStore.get(el); if(!s){ const L=String(el.value||'').length; s={start:L, end:L, dir:'none'}; _selStore.set(el, s); } return s; };\n"
        "  for (const cn of ['HTMLInputElement','HTMLTextAreaElement']) {\n"
        "    const cp = globalThis[cn] && globalThis[cn].prototype;\n"
        "    if (cp) {\n"
        "      cp.setSelectionRange = function(start, end, dir='none'){ const len=String(this.value||'').length; let st=Math.max(0, Math.min(len, start>>>0)); let en=Math.max(0, Math.min(len, end>>>0)); if(st>en) st=en; _selStore.set(this, { start: st, end: en, dir: String(dir||'none') }); };\n"
        "      Object.defineProperty(cp, 'selectionStart', { get(){ return _getSel(this).start; }, set(v){ const s=_getSel(this); this.setSelectionRange(v, Math.max(v>>>0, s.end), s.dir); }, configurable: true });\n"
        "      Object.defineProperty(cp, 'selectionEnd', { get(){ return _getSel(this).end; }, set(v){ const s=_getSel(this); this.setSelectionRange(Math.min(s.start, v>>>0), v, s.dir); }, configurable: true });\n"
        "      Object.defineProperty(cp, 'selectionDirection', { get(){ return _getSel(this).dir; }, set(v){ const s=_getSel(this); s.dir=String(v||'none'); }, configurable: true });\n"
        "    }\n"
        "  }\n"
        "    const _uncheckOtherRadios = (rad, skipEl=null) => {\n"
        "      const nm = rad.getAttribute('name'); if (!nm) return null;\n"
        "      const root = rad.getRootNode ? rad.getRootNode() : (rad.ownerDocument || document);\n"
        "      if (!root || !root.querySelectorAll) return null;\n"
        "      let prevOn = null;\n"
        "      for (const el of root.querySelectorAll('input')) {\n"
        "        if (el !== rad && el !== skipEl && el.type === 'radio' && el.getAttribute('name') === nm && el.form === rad.form) {\n"
        "          if (el.checked) prevOn = el;\n"
        "          _dirtyChk.set(el, true); _chkVal.set(el, false);\n"
        "          if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(el, false);\n"
        "        }\n"
        "      }\n"
        "      return prevOn;\n"
        "    };\n"
        "    Object.defineProperty(ip, 'checked', { get(){ return _dirtyChk.has(this) ? !!_chkVal.get(this) : this.hasAttribute('checked'); }, set(v){ const b=!!v; _dirtyChk.set(this, true); _chkVal.set(this, b); if(globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(this, b); if(b&&this.type==='radio') _uncheckOtherRadios(this); }, configurable: true });\n"
        "    const _isActTarget = (el) => {\n"
        "      if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return false;\n"
        "      const ln = el.localName;\n"
        "      if (ln === 'input') return el.type !== 'hidden';\n"
        "      if (ln === 'button' || ln === 'option' || ln === 'label') return true;\n"
        "      if ((ln === 'a' || ln === 'area') && el.hasAttribute('href')) return true;\n"
        "      if (ln === 'summary' && el.parentNode && el.parentNode.localName === 'details') return true;\n"
        "      return false;\n"
        "    };\n"
        "    const _syncInlineOnPath = (node, evType) => {\n"
        "      const prop = 'on' + evType; let c = node;\n"
        "      while (c) {\n"
        "        if (c.nodeType === 1 && (c.namespaceURI==='http://www.w3.org/1999/xhtml'||c.namespaceURI==='http://www.w3.org/2000/svg')) {\n"
        "          const attrV = c.getAttributeNS(null, prop);\n"
        "          if (attrV !== null && (c[prop] === null || c[prop] === undefined)) { try{ c[prop] = new Function('event', 'with(this.ownerDocument||document){with(this){'+attrV+'}}'); }catch(_){} }\n"
        "        }\n"
        "        c = c.parentNode;\n"
        "      }\n"
        "    };\n"
        "    const _origDisp = ep.dispatchEvent;\n"
        "    const _runActivationDispatch = (target, ev, baseDisp) => {\n"
        "      if (ev && ev.type) _syncInlineOnPath(target, ev.type);\n"
        "      if (!(ev instanceof globalThis.MouseEvent) || ev.type !== 'click') return baseDisp.call(target, ev);\n"
        "      let act = null;\n"
        "      let cur = target;\n"
        "      while (cur) {\n"
        "        if (cur.nodeType === 1 && _isActTarget(cur)) {\n"
        "          if (cur.localName === 'label') {\n"
        "            const cId = cur.getAttribute('for');\n"
        "            const ctl = cId ? (cur.getRootNode().getElementById ? cur.getRootNode().getElementById(cId) : document.getElementById(cId)) : cur.querySelector('button,input,select,textarea');\n"
        "            if (ctl && !ctl.disabled) act = ctl;\n"
        "            break;\n"
        "          }\n"
        "          act = cur; break;\n"
        "        }\n"
        "        if (!ev.bubbles) break;\n"
        "        cur = cur.parentNode || (ev.composed ? cur.host : null);\n"
        "      }\n"
        "      let kind = '', oldChk = false, oldIndet = false, dis = false, prevRad = null;\n"
        "      if (act && act.localName === 'input') {\n"
        "        const tp = act.type; dis = !!act.disabled;\n"
        "        if (tp === 'checkbox' || tp === 'radio') {\n"
        "          kind = tp; oldChk = !!act.checked; oldIndet = !!act.indeterminate;\n"
        "          if (tp === 'checkbox') { act.checked = !oldChk; act.indeterminate = false; }\n"
        "          else { prevRad = _uncheckOtherRadios(act); _dirtyChk.set(act, true); _chkVal.set(act, true); if(globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(act, true); }\n"
        "        }\n"
        "      }\n"
        "      const ok = baseDisp.call(target, ev);\n"
        "      const canceled = ev.defaultPrevented || !ok;\n"
        "      if (act) {\n"
        "        const actDis = !!act.disabled;\n"
        "        if (kind) {\n"
        "          if (canceled || dis) {\n"
        "            if (canceled) {\n"
        "              if (kind === 'radio') { _dirtyChk.set(act, true); _chkVal.set(act, oldChk); if(globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(act, oldChk); if (prevRad) { _dirtyChk.set(prevRad, true); _chkVal.set(prevRad, true); if(globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(prevRad, true); } }\n"
        "              else { act.checked = oldChk; act.indeterminate = oldIndet; }\n"
        "            }\n"
        "          } else if (act.isConnected) {\n"
        "            act.dispatchEvent(new globalThis.Event('input', { bubbles: true, composed: true }));\n"
        "            act.dispatchEvent(new globalThis.Event('change', { bubbles: true }));\n"
        "          }\n"
        "        } else if (!canceled && !actDis && act.isConnected) {\n"
        "          const aln = act.localName;\n"
        "          if (aln === 'input' && (act.type === 'submit' || act.type === 'image') && act.form) {\n"
        "            act.form.dispatchEvent(new globalThis.Event('submit', { bubbles: false, cancelable: true }));\n"
        "          } else if (aln === 'input' && act.type === 'reset' && act.form) {\n"
        "            act.form.dispatchEvent(new globalThis.Event('reset', { bubbles: false, cancelable: true }));\n"
        "          } else if (aln === 'button' && act.form) {\n"
        "            const btp = String(act.getAttribute('type') || 'submit').toLowerCase();\n"
        "            if (btp === 'submit') act.form.dispatchEvent(new globalThis.Event('submit', { bubbles: false, cancelable: true }));\n"
        "            else if (btp === 'reset') act.form.dispatchEvent(new globalThis.Event('reset', { bubbles: false, cancelable: true }));\n"
        "          } else if ((aln === 'a' || aln === 'area') && act.hasAttribute('href')) {\n"
        "            const hr = act.getAttribute('href') || '';\n"
        "            if (hr.startsWith('#')) { const oldU = globalThis.location.href; globalThis.location.hash = hr; if(globalThis._gravitySetTargetFrag) globalThis._gravitySetTargetFrag(hr); const he = new globalThis.HashChangeEvent('hashchange', { oldURL: oldU, newURL: globalThis.location.href, bubbles: true }); globalThis.dispatchEvent(he); }\n"
        "          } else if (aln === 'summary' && act.parentNode && act.parentNode.localName === 'details') {\n"
        "            const det = act.parentNode;\n"
        "            if (det.hasAttribute('open')) det.removeAttribute('open'); else det.setAttribute('open', '');\n"
        "            det.dispatchEvent(new globalThis.Event('toggle', { bubbles: false }));\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "      return ok;\n"
        "    };\n"
        "    ep.dispatchEvent = function(ev){ return _runActivationDispatch(this, ev, _origDisp); };\n"
        "    if (globalThis.Node) globalThis.Node.prototype.dispatchEvent = ep.dispatchEvent;\n"
        "    ep.click = function(){ if(this._clickBusy) return; if((this.localName==='input'||this.localName==='button')&&this.disabled) return; this._clickBusy=true; try{ const ev=new globalThis.MouseEvent('click', { bubbles:true, cancelable:true, composed:true, view:globalThis }); return this.dispatchEvent(ev); } finally { this._clickBusy=false; } };\n"
        "  }\n"
        "  const _slDesc = Object.getOwnPropertyDescriptor(ep, 'scrollLeft');\n"
        "  const _stDesc = Object.getOwnPropertyDescriptor(ep, 'scrollTop');\n"
        "  const _pendingScrolls = new Set(); const _knownScrollers = new Map(); let _scrollScheduled = false;\n"
        "  const _flushScrolls = () => {\n"
        "    _scrollScheduled = false;\n"
        "    for (const [el, prev] of Array.from(_knownScrollers.entries())) {\n"
        "      const curL = _slDesc ? _slDesc.get.call(el) : 0; const curT = _stDesc ? _stDesc.get.call(el) : 0;\n"
        "      if (curL !== prev.l || curT !== prev.t) { prev.l = curL; prev.t = curT; _pendingScrolls.add(el); }\n"
        "    }\n"
        "    const items = Array.from(_pendingScrolls); _pendingScrolls.clear();\n"
        "    for (const el of items) {\n"
        "      const isRoot = (el === document.documentElement || el === document.body);\n"
        "      const tgt = isRoot ? document : el;\n"
        "      tgt.dispatchEvent(new globalThis.Event('scroll', { bubbles: isRoot }));\n"
        "      tgt.dispatchEvent(new globalThis.Event('scrollend', { bubbles: isRoot }));\n"
        "    }\n"
        "  };\n"
        "  const _queueScroll = el => { const curL=_slDesc?_slDesc.get.call(el):0; const curT=_stDesc?_stDesc.get.call(el):0; _knownScrollers.set(el, {l:curL, t:curT}); _pendingScrolls.add(el); if(!_scrollScheduled){ _scrollScheduled = true; globalThis.setTimeout(_flushScrolls, 0); } };\n"
        "  const _fixupInertFocus = () => {\n"
        "    const ae = globalThis._gravityRawActiveElement ? globalThis._gravityRawActiveElement() : document.activeElement;\n"
        "    if (!ae || ae === document.body || ae === document.documentElement) return;\n"
        "    let cur = ae; let bad = !ae.isConnected;\n"
        "    while (cur && !bad) {\n"
        "      if (cur.nodeType === 1) {\n"
        "        if (cur.hasAttribute('inert') || cur.hasAttribute('hidden') || cur.hasAttribute('disabled')) { bad = true; break; }\n"
        "        try { if (globalThis.getComputedStyle(cur).display === 'none') { bad = true; break; } } catch(_){}\n"
        "      }\n"
        "      cur = cur.parentNode || cur.host;\n"
        "    }\n"
        "    if (bad) {\n"
        "      if (globalThis._gravityClearFocus) globalThis._gravityClearFocus();\n"
        "      ae.dispatchEvent(new globalThis.FocusEvent('blur', { bubbles: false, composed: true, relatedTarget: null }));\n"
        "      ae.dispatchEvent(new globalThis.FocusEvent('focusout', { bubbles: true, composed: true, relatedTarget: null }));\n"
        "    }\n"
        "  };\n"
        "  const _origFocus = ep.focus;\n"
        "  if (_origFocus) ep.focus = function(){\n"
        "    if (!this || !this.isConnected) return;\n"
        "    const ln = this.localName;\n"
        "    const canFocus = (ln==='input'||ln==='textarea'||ln==='select'||ln==='button'||((ln==='a'||ln==='area')&&this.hasAttribute('href'))||this.hasAttribute('tabindex')||this.isContentEditable);\n"
        "    if (!canFocus) { _origFocus.call(this); return; }\n"
        "    const prev = globalThis._gravityRawActiveElement ? globalThis._gravityRawActiveElement() : document.activeElement;\n"
        "    if (prev === this) return;\n"
        "    if (prev && prev !== document.body && prev !== document.documentElement) {\n"
        "      if (globalThis._gravityClearFocus) globalThis._gravityClearFocus();\n"
        "      prev.dispatchEvent(new globalThis.FocusEvent('blur', { bubbles: false, composed: true, relatedTarget: this }));\n"
        "      prev.dispatchEvent(new globalThis.FocusEvent('focusout', { bubbles: true, composed: true, relatedTarget: this }));\n"
        "      const nowAe = globalThis._gravityRawActiveElement ? globalThis._gravityRawActiveElement() : document.activeElement;\n"
        "      if ((nowAe && nowAe !== document.body && nowAe !== document.documentElement) || !this.isConnected) return;\n"
        "    }\n"
        "    _origFocus.call(this);\n"
        "    const curAe = globalThis._gravityRawActiveElement ? globalThis._gravityRawActiveElement() : document.activeElement;\n"
        "    if (curAe === this) {\n"
        "      this.dispatchEvent(new globalThis.FocusEvent('focus', { bubbles: false, composed: true, relatedTarget: prev || null }));\n"
        "      this.dispatchEvent(new globalThis.FocusEvent('focusin', { bubbles: true, composed: true, relatedTarget: prev || null }));\n"
        "    }\n"
        "  };\n"
        "  const _origRAF = globalThis.requestAnimationFrame;\n"
        "  let _lastRafTs = -1;\n"
        "  if (_origRAF) globalThis.requestAnimationFrame = cb => _origRAF(ts => { if (ts !== _lastRafTs) { _lastRafTs = ts; _fixupInertFocus(); _flushScrolls(); } return cb(ts); });\n"
        "  class XPathException extends Error { constructor(code, msg){ super(msg||'XPathException'); this.code=code; this.name='XPathException'; } }\n"
        "  XPathException.INVALID_EXPRESSION_ERR = 51; XPathException.TYPE_ERR = 52;\n"
        "  globalThis.XPathException = XPathException;\n"
        "  class XPathResult {\n"
        "    constructor(rt, val){\n"
        "      this.resultType = rt; this.invalidIteratorState = false;\n"
        "      this._idx = 0; this._nodes = Array.isArray(val) ? val : []; this._val = val;\n"
        "    }\n"
        "    get numberValue(){ if(this.resultType!==1) throw new DOMException('TypeError','TypeError'); return Number(this._val); }\n"
        "    get stringValue(){ if(this.resultType!==2) throw new DOMException('TypeError','TypeError'); return String(this._val); }\n"
        "    get booleanValue(){ if(this.resultType!==3) throw new DOMException('TypeError','TypeError'); return Boolean(this._val); }\n"
        "    get singleNodeValue(){ if(this.resultType!==8&&this.resultType!==9) throw new DOMException('TypeError','TypeError'); return this._nodes.length?this._nodes[0]:null; }\n"
        "    get snapshotLength(){ if(this.resultType!==6&&this.resultType!==7) throw new DOMException('TypeError','TypeError'); return this._nodes.length; }\n"
        "    iterateNext(){ if(this.resultType!==4&&this.resultType!==5) throw new DOMException('TypeError','TypeError'); return (this._idx<this._nodes.length)?this._nodes[this._idx++]:null; }\n"
        "    snapshotItem(i){ if(this.resultType!==6&&this.resultType!==7) throw new DOMException('TypeError','TypeError'); const idx=i>>>0; return idx<this._nodes.length?this._nodes[idx]:null; }\n"
        "  }\n"
        "  Object.assign(XPathResult, { ANY_TYPE:0, NUMBER_TYPE:1, STRING_TYPE:2, BOOLEAN_TYPE:3, UNORDERED_NODE_ITERATOR_TYPE:4, ORDERED_NODE_ITERATOR_TYPE:5, UNORDERED_NODE_SNAPSHOT_TYPE:6, ORDERED_NODE_SNAPSHOT_TYPE:7, ANY_UNORDERED_NODE_TYPE:8, FIRST_ORDERED_NODE_TYPE:9 });\n"
        "  Object.assign(XPathResult.prototype, XPathResult);\n"
        "  globalThis.XPathResult = XPathResult;\n"
        "  const _xpStr = v => Array.isArray(v) ? (v.length ? String(v[0].nodeType===2?v[0].value:(v[0].textContent||'')) : '') : String(v);\n"
        "  const _xpNum = v => { const s = typeof v === 'number' ? v : Number(_xpStr(v).trim() === '' ? NaN : _xpStr(v)); return s; };\n"
        "  const _xpBool = v => Array.isArray(v) ? v.length > 0 : Boolean(v);\n"
        "  const _xpOrderNodes = (arr, ctx) => {\n"
        "    if (arr.length <= 1) return arr.slice();\n"
        "    const roots = []; const seenRoots = new Set();\n"
        "    for (const item of arr) { let r = (item && item.nodeType === 2 && item.ownerElement) ? item.ownerElement : item; while (r && r.parentNode) r = r.parentNode; if (r && !seenRoots.has(r)) { seenRoots.add(r); roots.push(r); } }\n"
        "    if (!roots.length) { let r = ctx; while (r && r.parentNode) r = r.parentNode; if (r) roots.push(r); }\n"
        "    const idxMap = new Map(); let k = 0;\n"
        "    for (const r of roots) {\n"
        "      const stack = [r];\n"
        "      while (stack.length) {\n"
        "        const n = stack.pop(); idxMap.set(n, k); k += 2;\n"
        "        for (let c = n.lastChild; c; c = c.previousSibling) stack.push(c);\n"
        "      }\n"
        "    }\n"
        "    const orderOf = n => (n && n.nodeType === 2 && n.ownerElement) ? ((idxMap.get(n.ownerElement) ?? -2) + 1) : (idxMap.get(n) ?? 0);\n"
        "    const seen = new Set(); const out = [];\n"
        "    for (const n of arr) if (n && !seen.has(n)) { seen.add(n); out.push(n); }\n"
        "    out.sort((a, b) => orderOf(a) - orderOf(b));\n"
        "    return out;\n"
        "  };\n"
        "  const _xpStep = (nodes, axis, test, preds) => {\n"
        "    const matchTest = (n, isAttr) => {\n"
        "      if (!n) return false;\n"
        "      if (test === 'node()') return true;\n"
        "      if (test === 'text()') return n.nodeType === 3 || n.nodeType === 4;\n"
        "      if (test === 'comment()') return n.nodeType === 8;\n"
        "      if (test === 'processing-instruction()') return n.nodeType === 7;\n"
        "      if (isAttr) return test === '*' || (n.nodeName === test || n.localName === test);\n"
        "      if (n.nodeType !== 1) return false;\n"
        "      if (test === '*') return true;\n"
        "      const col = test.indexOf(':'); const ln = col >= 0 ? test.slice(col + 1) : test;\n"
        "      return (n.localName || n.nodeName) === ln;\n"
        "    };\n"
        "    const out = [];\n"
        "    for (const ctx of nodes) {\n"
        "      let cands = []; const isAttr = (axis === 'attribute');\n"
        "      if (axis === 'self') cands = [ctx];\n"
        "      else if (axis === 'parent') cands = ctx.parentNode ? [ctx.parentNode] : [];\n"
        "      else if (axis === 'child') { for (let c = ctx.firstChild; c; c = c.nextSibling) cands.push(c); }\n"
        "      else if (axis === 'attribute') cands = Array.from(ctx.attributes || []);\n"
        "      else if (axis === 'descendant' || axis === 'descendant-or-self') {\n"
        "        const st = []; if (axis === 'descendant-or-self') st.push(ctx); else for (let c = ctx.lastChild; c; c = c.previousSibling) st.push(c);\n"
        "        while (st.length) { const x = st.pop(); cands.push(x); for (let c = x.lastChild; c; c = c.previousSibling) st.push(c); }\n"
        "      } else if (axis === 'ancestor' || axis === 'ancestor-or-self') {\n"
        "        let p = axis === 'ancestor-or-self' ? ctx : ctx.parentNode; while (p) { cands.push(p); p = p.parentNode; }\n"
        "      } else if (axis === 'following-sibling') { let s = ctx.nextSibling; while (s) { cands.push(s); s = s.nextSibling; } }\n"
        "      else if (axis === 'preceding-sibling') { let s = ctx.previousSibling; while (s) { cands.push(s); s = s.previousSibling; } }\n"
        "      let matched = cands.filter(c => matchTest(c, isAttr));\n"
        "      matched = _xpApplyPreds(matched, preds);\n"
        "      for (const m of matched) out.push(m);\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _xpApplyPreds = (arr, preds) => {\n"
        "    let matched = arr;\n"
        "    for (const p of preds) {\n"
        "      const len = matched.length; const next = [];\n"
        "      for (let i = 0; i < len; i++) { const pv = _xpEvalExpr(p, matched[i], i + 1, len); if (typeof pv === 'number' ? pv === (i + 1) : _xpBool(pv)) next.push(matched[i]); }\n"
        "      matched = next;\n"
        "    }\n"
        "    return matched;\n"
        "  };\n"
        "  const _xpParseSteps = path => {\n"
        "    const steps = []; let i = 0, s = path.trim();\n"
        "    while (i < s.length) {\n"
        "      const prevI = i;\n"
        "      let axis = 'child';\n"
        "      if (s.startsWith('//', i)) { steps.push({ axis:'descendant-or-self', test:'node()', preds:[] }); i += 2; }\n"
        "      else if (s[i] === '/') { i++; }\n"
        "      if (i >= s.length) break;\n"
        "      if (s.startsWith('..', i) && (i + 2 === s.length || s[i + 2] === '/' || s[i + 2] === '[')) { axis = 'parent'; steps.push({ axis, test:'node()', preds:[] }); i += 2; continue; }\n"
        "      if (s[i] === '.' && (i + 1 === s.length || s[i + 1] === '/' || s[i + 1] === '[')) { axis = 'self'; steps.push({ axis, test:'node()', preds:[] }); i += 1; continue; }\n"
        "      if (s[i] === '@') { axis = 'attribute'; i++; }\n"
        "      else { const dc = s.indexOf('::', i); const sl = s.indexOf('/', i); const br = s.indexOf('[', i); if (dc > i && (sl < 0 || dc < sl) && (br < 0 || dc < br)) { axis = s.slice(i, dc).trim(); i = dc + 2; } }\n"
        "      let j = i; let pd = 0;\n"
        "      while (j < s.length) { const c = s[j]; if (c === '(') pd++; else if (c === ')' && pd > 0) pd--; else if (pd === 0 && (c === '/' || c === '[')) break; j++; }\n"
        "      const test = s.slice(i, j).trim() || '*'; i = j; const preds = [];\n"
        "      while (i < s.length && s[i] === '[') { let d = 1, k = i + 1, q = ''; while (k < s.length && d > 0) { const c = s[k]; if (q) { if (c === q) q = ''; } else { if (c === '\\'' || c === '\"') q = c; else if (c === '[') d++; else if (c === ']') d--; } k++; } preds.push(s.slice(i + 1, k - 1).trim()); i = k; }\n"
        "      steps.push({ axis, test, preds });\n"
        "      if (i === prevI) i++;\n"
        "    }\n"
        "    return steps;\n"
        "  };\n"
        "  const _xpEvalPath = (p, ctx) => {\n"
        "    let s = p.trim(); let cur;\n"
        "    if (s.startsWith('//')) { let r = ctx; while (r && r.parentNode) r = r.parentNode; cur = [r]; }\n"
        "    else if (s.startsWith('/')) { let r = ctx; while (r && r.parentNode) r = r.parentNode; cur = [r]; if (s === '/') return cur; }\n"
        "    else cur = [ctx];\n"
        "    const steps = _xpParseSteps(s);\n"
        "    for (const st of steps) cur = _xpStep(cur, st.axis, st.test, st.preds);\n"
        "    return _xpOrderNodes(cur, ctx);\n"
        "  };\n"
        "  const _xpStripParens = s => {\n"
        "    while (s.length >= 2 && s[0] === '(' && s[s.length - 1] === ')') {\n"
        "      let d = 0, q = '', ok = true;\n"
        "      for (let i = 0; i < s.length; i++) { const c = s[i]; if (q) { if (c === q) q = ''; } else { if (c === '\\'' || c === '\"') q = c; else if (c === '(') d++; else if (c === ')') { d--; if (d === 0 && i < s.length - 1) { ok = false; break; } } } }\n"
        "      if (!ok || d !== 0) break;\n"
        "      s = s.slice(1, -1).trim();\n"
        "    }\n"
        "    return s;\n"
        "  };\n"
        "  const _xpEvalExpr = (expr, ctx, pos=1, size=1) => {\n"
        "    const s = _xpStripParens(String(expr || '').trim());\n"
        "    if ((s.startsWith(\"'\") && s.endsWith(\"'\")) || (s.startsWith('\"') && s.endsWith('\"'))) return s.slice(1, -1);\n"
        "    if (/^-?\\d+(?:\\.\\d+)?$/.test(s)) return Number(s);\n"
        "    if (s === 'true()') return true; if (s === 'false()') return false;\n"
        "    if (s === 'position()') return pos; if (s === 'last()') return size;\n"
        "    if (s.startsWith('id(') && s.endsWith(')')) { const arg = _xpStr(_xpEvalExpr(s.slice(3, -1), ctx, pos, size)); const d = ctx.nodeType===9 ? ctx : (ctx.ownerDocument || document); const ids = arg.trim().split(/\\s+/).filter(Boolean); const out=[]; if (ids.length > 4 && d) { const idSet = new Set(ids); const idMap = new Map(); const st = [d]; while (st.length) { const n = st.pop(); if (n.nodeType === 1 && n.getAttribute) { const v = n.getAttribute('id'); if (v && idSet.has(v) && !idMap.has(v)) idMap.set(v, n); } for (let c = n.lastChild; c; c = c.previousSibling) st.push(c); } for (const idv of ids) { const el = idMap.get(idv); if (el) out.push(el); } } else { for (const idv of ids) { if (d && d.getElementById) { const el=d.getElementById(idv); if (el) out.push(el); } } } return out; }\n"
        "    if (s.startsWith('not(') && s.endsWith(')')) return !_xpBool(_xpEvalExpr(s.slice(4, -1), ctx, pos, size));\n"
        "    if (s.startsWith('count(') && s.endsWith(')')) { const v = _xpEvalExpr(s.slice(6, -1), ctx, pos, size); return Array.isArray(v) ? v.length : 0; }\n"
        "    if (s.startsWith('string(') && s.endsWith(')')) return _xpStr(_xpEvalExpr(s.slice(7, -1), ctx, pos, size));\n"
        "    if (s.startsWith('boolean(') && s.endsWith(')')) return _xpBool(_xpEvalExpr(s.slice(8, -1), ctx, pos, size));\n"
        "    if (s.startsWith('number(') && s.endsWith(')')) return _xpNum(_xpEvalExpr(s.slice(7, -1), ctx, pos, size));\n"
        "    const unionParts = []; { let pd = 0, bd = 0, q = '', st = 0; for (let i = 0; i < s.length; i++) { const c = s[i]; if (q) { if (c === q) q = ''; } else { if (c === '\\'' || c === '\"') q = c; else if (c === '(') pd++; else if (c === ')' && pd > 0) pd--; else if (c === '[') bd++; else if (c === ']' && bd > 0) bd--; else if (c === '|' && pd === 0 && bd === 0) { unionParts.push(s.slice(st, i).trim()); st = i + 1; } } } unionParts.push(s.slice(st).trim()); }\n"
        "    if (unionParts.length > 1) { const all = []; for (const up of unionParts) { const r = _xpEvalExpr(up, ctx, pos, size); if (Array.isArray(r)) all.push(...r); } return _xpOrderNodes(all, ctx); }\n"
        "    if (s.startsWith('(')) {\n"
        "      let pd = 0, q = '', ci = -1;\n"
        "      for (let i = 0; i < s.length; i++) { const c = s[i]; if (q) { if (c === q) q = ''; } else { if (c === '\\'' || c === '\"') q = c; else if (c === '(') pd++; else if (c === ')') { pd--; if (pd === 0) { ci = i; break; } } } }\n"
        "      if (ci > 0 && ci < s.length - 1) {\n"
        "        const rest = s.slice(ci + 1).trim();\n"
        "        if (rest.startsWith('[')) {\n"
        "          const preds = []; let k = 0;\n"
        "          while (k < rest.length && rest[k] === '[') {\n"
        "            let bd = 0, q2 = '', eb = -1;\n"
        "            for (let i = k; i < rest.length; i++) { const c = rest[i]; if (q2) { if (c === q2) q2 = ''; } else { if (c === '\\'' || c === '\"') q2 = c; else if (c === '[') bd++; else if (c === ']') { bd--; if (bd === 0) { eb = i; break; } } } }\n"
        "            if (eb < 0) break; preds.push(rest.slice(k + 1, eb)); k = eb + 1; while (k < rest.length && /\\s/.test(rest[k])) k++;\n"
        "          }\n"
        "          if (k === rest.length && preds.length > 0) {\n"
        "            const base = _xpEvalExpr(s.slice(1, ci), ctx, pos, size);\n"
        "            return Array.isArray(base) ? _xpApplyPreds(_xpOrderNodes(base, ctx), preds) : base;\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
            "    if (s.includes('=') || s.includes('<') || s.includes('>')) for (const op of ['!=', '=', '<=', '>=', '<', '>']) { let pd = 0, bd = 0, q = ''; for (let i = 0; i < s.length; i++) { const c = s[i]; if (q) { if (c === q) q = ''; } else { if (c === '\\'' || c === '\"') q = c; else if (c === '(') pd++; else if (c === ')' && pd > 0) pd--; else if (c === '[') bd++; else if (c === ']' && bd > 0) bd--; else if (pd === 0 && bd === 0 && s.startsWith(op, i)) { const L = _xpStr(_xpEvalExpr(s.slice(0, i), ctx, pos, size)); const R = _xpStr(_xpEvalExpr(s.slice(i + op.length), ctx, pos, size)); if (op === '=') return L === R; if (op === '!=') return L !== R; if (op === '<') return Number(L) < Number(R); if (op === '<=') return Number(L) <= Number(R); if (op === '>') return Number(L) > Number(R); return Number(L) >= Number(R); } } } }\n"
        "    return _xpEvalPath(s, ctx);\n"
        "  };\n"
        "  class XPathExpression {\n"
        "    constructor(expr, resolver){ if(!expr||typeof expr!=='string'||/[\\[\\(][^\\]\\)]*$/.test(expr)) throw new DOMException('Invalid XPath','SyntaxError'); this._expr=expr; this._res=resolver||null; }\n"
        "    evaluate(ctxNode, type=0, res=null){\n"
        "      if(!ctxNode||!ctxNode.nodeType) throw new TypeError('XPath evaluate requires Node');\n"
        "      const raw = _xpEvalExpr(this._expr, ctxNode);\n"
        "      const want = (type === 0) ? (typeof raw === 'number' ? 1 : (typeof raw === 'string' ? 2 : (typeof raw === 'boolean' ? 3 : 4))) : type;\n"
        "      if (want === 1) return new XPathResult(1, _xpNum(raw));\n"
        "      if (want === 2) return new XPathResult(2, _xpStr(raw));\n"
        "      if (want === 3) return new XPathResult(3, _xpBool(raw));\n"
        "      if (!Array.isArray(raw)) throw new DOMException('TypeError','TypeError');\n"
        "      return new XPathResult(want, raw);\n"
        "    }\n"
        "  }\n"
        "  class XPathEvaluator {\n"
        "    createExpression(e, r){ return new XPathExpression(e, r); }\n"
        "    createNSResolver(n){ return n; }\n"
        "    evaluate(e, ctxNode, resolver=null, type=0, res=null){ return new XPathExpression(e, resolver).evaluate(ctxNode, type, res); }\n"
        "  }\n"
        "  globalThis.XPathExpression = XPathExpression; globalThis.XPathEvaluator = XPathEvaluator;\n"
        "  const _xpEv = new XPathEvaluator();\n"
        "  document.createExpression = _xpEv.createExpression.bind(_xpEv); ddProto.createExpression = document.createExpression;\n"
        "  document.createNSResolver = _xpEv.createNSResolver.bind(_xpEv); ddProto.createNSResolver = document.createNSResolver;\n"
        "  document.evaluate = _xpEv.evaluate.bind(_xpEv); ddProto.evaluate = document.evaluate;\n"
        "  if (_slDesc && _slDesc.set) Object.defineProperty(ep, 'scrollLeft', { get: _slDesc.get, set(v){ const prev=_slDesc.get.call(this); _slDesc.set.call(this, v); if(_slDesc.get.call(this)!==prev) _queueScroll(this); }, configurable: true });\n"
        "  if (_stDesc && _stDesc.set) Object.defineProperty(ep, 'scrollTop', { get: _stDesc.get, set(v){ const prev=_stDesc.get.call(this); _stDesc.set.call(this, v); if(_stDesc.get.call(this)!==prev) _queueScroll(this); }, configurable: true });\n"
        "  ep.scroll = ep.scrollTo = function(xOrOpts, y){ if(typeof xOrOpts==='object'&&xOrOpts!==null){ if(xOrOpts.left!==undefined) this.scrollLeft=Number(xOrOpts.left)||0; if(xOrOpts.top!==undefined) this.scrollTop=Number(xOrOpts.top)||0; } else if(arguments.length>=2){ this.scrollLeft=Number(xOrOpts)||0; this.scrollTop=Number(y)||0; } };\n"
        "  ep.scrollBy = function(xOrOpts, y){ if(typeof xOrOpts==='object'&&xOrOpts!==null){ if(xOrOpts.left!==undefined) this.scrollLeft+=Number(xOrOpts.left)||0; if(xOrOpts.top!==undefined) this.scrollTop+=Number(xOrOpts.top)||0; } else if(arguments.length>=2){ this.scrollLeft+=Number(xOrOpts)||0; this.scrollTop+=Number(y)||0; } };\n"
        "  globalThis.scroll = globalThis.scrollTo; globalThis.scrollBy = (x,y) => { const se=document.scrollingElement; if(se) se.scrollBy(x,y); };\n"
        "  Object.defineProperty(globalThis, 'scrollX', { get(){ const se=document.scrollingElement; return se?se.scrollLeft:0; }, configurable: true });\n"
        "  Object.defineProperty(globalThis, 'scrollY', { get(){ const se=document.scrollingElement; return se?se.scrollTop:0; }, configurable: true });\n"
        "  Object.defineProperty(globalThis, 'pageXOffset', { get(){ return globalThis.scrollX; }, configurable: true });\n"
        "  Object.defineProperty(globalThis, 'pageYOffset', { get(){ return globalThis.scrollY; }, configurable: true });\n"
        "  if (globalThis._gravitySyncIds) globalThis._gravitySyncIds();\n"
        "  for (const inm of ['Event','CustomEvent','EventTarget','AbortController','AbortSignal','Observable','Subscriber','Navigation','NavigateEvent','Node','Document','XMLDocument','DOMImplementation','DocumentFragment','ShadowRoot','MutationObserver','MutationRecord','ProcessingInstruction','DocumentType','Element','Attr','NamedNodeMap','CharacterData','Text','CDATASection','Comment','NodeIterator','TreeWalker','NodeFilter','NodeList','HTMLCollection','DOMTokenList','AbstractRange','Range','StaticRange','OpaqueRange','Highlight','HighlightRegistry']) { if (inm in globalThis) Object.defineProperty(globalThis, inm, { value: globalThis[inm], writable: true, configurable: true, enumerable: false }); }\n"
        "})(_gravityDetachedDocProto, _gravityElProto);";
    std::string boot_trav;
    boot_trav.reserve(kBootDomTraversalPart1aJs.size() + kBootDomTraversalPart1bJs.size() +
                      kBootDomTraversalPart1cJs.size() + kBootDomTraversalPart2Js.size());
    boot_trav.append(kBootDomTraversalPart1aJs);
    boot_trav.append(kBootDomTraversalPart1bJs);
    boot_trav.append(kBootDomTraversalPart1cJs);
    boot_trav.append(kBootDomTraversalPart2Js);
    JSValue br_tr = JS_Eval(ctx, boot_trav.data(), boot_trav.size(),
                            "<gravity-boot-traversal>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br_tr)) record_js_exception(vm);
    JS_FreeValue(ctx, br_tr);
    JSValue glob_obj = JS_GetGlobalObject(ctx);
    auto get_proto_of = [&](const char* cname) -> JSValue {
        JSValue ctor = JS_GetPropertyStr(ctx, glob_obj, cname);
        JSValue pr = JS_GetPropertyStr(ctx, ctor, "prototype");
        JS_FreeValue(ctx, ctor);
        return JS_IsObject(pr) ? pr : JS_UNDEFINED;
    };
    vm->node_proto = get_proto_of("Node");
    vm->elem_proto = get_proto_of("Element");
    vm->char_data_proto = get_proto_of("CharacterData");
    vm->text_proto = get_proto_of("Text");
    vm->cdata_proto = get_proto_of("CDATASection");
    vm->comment_proto = get_proto_of("Comment");
    vm->frag_proto = get_proto_of("DocumentFragment");
    vm->shadow_root_proto = get_proto_of("ShadowRoot");
    vm->mutation_record_proto = get_proto_of("MutationRecord");
    vm->doctype_proto = get_proto_of("DocumentType");
    vm->pi_proto = get_proto_of("ProcessingInstruction");
    vm->html_elem_proto = get_proto_of("HTMLElement");
    vm->html_body_proto = get_proto_of("HTMLBodyElement");
    vm->html_unknown_proto = get_proto_of("HTMLUnknownElement");
    vm->svg_elem_proto = get_proto_of("SVGElement");
    vm->event_proto = get_proto_of("Event");
    vm->pageshow_proto = get_proto_of("PageTransitionEvent");
    vm->make_computed_style_fn = JS_GetPropertyStr(ctx, glob_obj, "_gravityMakeCS");
    struct TagProtoMap { const char* tag; const char* iface; };
    static constexpr TagProtoMap kTagProtoMap[] = {
        {"html", "HTMLHtmlElement"},         {"head", "HTMLHeadElement"},
        {"body", "HTMLBodyElement"},         {"frameset", "HTMLFrameSetElement"},
        {"dir", "HTMLDirectoryElement"},     {"font", "HTMLFontElement"},
        {"frame", "HTMLFrameElement"},       {"li", "HTMLLIElement"},
        {"param", "HTMLParamElement"},
        {"div", "HTMLDivElement"},           {"span", "HTMLSpanElement"},
        {"p", "HTMLParagraphElement"},       {"a", "HTMLAnchorElement"},
        {"area", "HTMLAreaElement"},         {"link", "HTMLLinkElement"},
        {"img", "HTMLImageElement"},         {"iframe", "HTMLIFrameElement"},
        {"script", "HTMLScriptElement"},     {"style", "HTMLStyleElement"},
        {"input", "HTMLInputElement"},       {"textarea", "HTMLTextAreaElement"},
        {"button", "HTMLButtonElement"},     {"form", "HTMLFormElement"},
        {"table", "HTMLTableElement"},       {"template", "HTMLTemplateElement"},
        {"title", "HTMLTitleElement"},       {"meta", "HTMLMetaElement"},
        {"base", "HTMLBaseElement"},         {"output", "HTMLOutputElement"},
        {"ul", "HTMLUListElement"},          {"ol", "HTMLOListElement"},
        {"dl", "HTMLDListElement"},          {"pre", "HTMLPreElement"},
        {"blockquote", "HTMLQuoteElement"},  {"q", "HTMLQuoteElement"},
        {"hr", "HTMLHRElement"},             {"br", "HTMLBRElement"},
        {"canvas", "HTMLCanvasElement"},     {"select", "HTMLSelectElement"},
        {"option", "HTMLOptionElement"},     {"optgroup", "HTMLOptGroupElement"},
        {"label", "HTMLLabelElement"},       {"fieldset", "HTMLFieldSetElement"},
        {"legend", "HTMLLegendElement"},     {"video", "HTMLVideoElement"},
        {"audio", "HTMLAudioElement"},       {"source", "HTMLSourceElement"},
        {"track", "HTMLTrackElement"},       {"object", "HTMLObjectElement"},
        {"embed", "HTMLEmbedElement"},       {"map", "HTMLMapElement"},
        {"del", "HTMLModElement"},           {"ins", "HTMLModElement"},
        {"caption", "HTMLTableCaptionElement"}, {"col", "HTMLTableColElement"},
        {"colgroup", "HTMLTableColElement"}, {"tr", "HTMLTableRowElement"},
        {"thead", "HTMLTableSectionElement"}, {"tbody", "HTMLTableSectionElement"},
        {"tfoot", "HTMLTableSectionElement"}, {"td", "HTMLTableCellElement"},
        {"th", "HTMLTableCellElement"},      {"data", "HTMLDataElement"},
        {"datalist", "HTMLDataListElement"}, {"details", "HTMLDetailsElement"},
        {"dialog", "HTMLDialogElement"},     {"meter", "HTMLMeterElement"},
        {"picture", "HTMLPictureElement"},   {"progress", "HTMLProgressElement"},
        {"slot", "HTMLSlotElement"},         {"time", "HTMLTimeElement"},
        {"h1", "HTMLHeadingElement"},        {"h2", "HTMLHeadingElement"},
        {"h3", "HTMLHeadingElement"},        {"h4", "HTMLHeadingElement"},
        {"h5", "HTMLHeadingElement"},        {"h6", "HTMLHeadingElement"},
    };
    for (const auto& m : kTagProtoMap) {
        JSValue tp = get_proto_of(m.iface);
        if (!JS_IsUndefined(tp)) vm->html_tag_protos.emplace(m.tag, tp);
    }
    JS_FreeValue(ctx, glob_obj);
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
    JS_SetInterruptHandler(vm->rt, &quickjs_interrupt_handler, vm);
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
        for (auto& kv : vm->detached_wrappers) JS_FreeValue(vm->ctx, kv.second);
        vm->detached_wrappers.clear();
        for (auto& kv : vm->iframe_doc_wrappers) JS_FreeValue(vm->ctx, kv.second);
        vm->iframe_doc_wrappers.clear();
        for (auto& kv : vm->html_tag_protos) JS_FreeValue(vm->ctx, kv.second);
        vm->html_tag_protos.clear();
        for (auto& kv : vm->detached_doc_wrappers) JS_FreeValue(vm->ctx, kv.second);
        vm->detached_doc_wrappers.clear();
        vm->adopted_host_elems.clear();
        JS_FreeValue(vm->ctx, vm->host_doc_obj);
        vm->host_doc_obj = JS_UNDEFINED;
        for (auto& kv : vm->custom_elements) {
            JS_FreeValue(vm->ctx, kv.second.ctor);
            for (JSValue r : kv.second.when_defined_resolvers) JS_FreeValue(vm->ctx, r);
        }
        vm->custom_elements.clear();
        for (auto& rkv : vm->scoped_custom_elements) {
            for (auto& kv : rkv.second) {
                JS_FreeValue(vm->ctx, kv.second.ctor);
                for (JSValue r : kv.second.when_defined_resolvers) JS_FreeValue(vm->ctx, r);
            }
        }
        vm->scoped_custom_elements.clear();
        for (auto& kv : vm->realm_wins_by_id) JS_FreeValue(vm->ctx, kv.second);
        vm->realm_wins_by_id.clear();
        for (auto& kv : vm->active_workers) JS_FreeValue(vm->ctx, kv.second);
        vm->active_workers.clear();
        {
            const std::vector<JsMutationObserverWrap*> obs_snap = vm->active_observers;
            vm->active_observers.clear();
            for (JsMutationObserverWrap* mw : obs_snap) {
                if (mw == nullptr) continue;
                mw->vm = nullptr;
                mw->obs_rc.reset();
                if (!JS_IsUndefined(mw->pinned_js_obj)) {
                    JSValue rel = mw->pinned_js_obj;
                    mw->pinned_js_obj = JS_UNDEFINED;
                    JS_FreeValue(vm->ctx, rel);
                }
            }
        }
        JS_FreeValue(vm->ctx, vm->notify_observers_fn);
        vm->notify_observers_fn = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->dispatch_channel_fn);
        vm->dispatch_channel_fn = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->node_proto); vm->node_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->elem_proto); vm->elem_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->char_data_proto); vm->char_data_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->text_proto); vm->text_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->cdata_proto); vm->cdata_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->comment_proto); vm->comment_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->frag_proto); vm->frag_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->shadow_root_proto); vm->shadow_root_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->mutation_record_proto); vm->mutation_record_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->doctype_proto); vm->doctype_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->pi_proto); vm->pi_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->html_elem_proto); vm->html_elem_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->html_body_proto); vm->html_body_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->html_unknown_proto); vm->html_unknown_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->svg_elem_proto); vm->svg_elem_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->event_proto); vm->event_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->pageshow_proto); vm->pageshow_proto = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->make_computed_style_fn); vm->make_computed_style_fn = JS_UNDEFINED;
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
    if (GravityDocument* hdoc = get_host_doc(vm); hdoc != nullptr) {
        if (vm->host.get_current_script != nullptr) {
            const GravityNodeId cur_s = vm->host.get_current_script(vm->host.host_ctx);
            if (cur_s != GRAVITY_NODE_INVALID) {
                vm->started_scripts.insert(doc_node_key(hdoc, cur_s));
            }
        }
        const size_t ncnt = gravity_document_node_count(hdoc);
        if (ncnt != vm->last_synced_node_count) {
            vm->last_synced_node_count = ncnt;
            JSValue glob = JS_GetGlobalObject(vm->ctx);
            JSValue fn = JS_GetPropertyStr(vm->ctx, glob, "_gravitySyncIds");
            if (JS_IsFunction(vm->ctx, fn)) {
                JSValue sr = JS_Call(vm->ctx, fn, glob, 0, nullptr);
                JS_FreeValue(vm->ctx, sr);
            }
            JS_FreeValue(vm->ctx, fn);
            JS_FreeValue(vm->ctx, glob);
        }
    }
    ScopedEvalBudget budget(vm);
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
                                  GravityNodeId target,
                                  void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || event_name == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const std::string_view ev_sv(event_name);
    if ((ev_sv == "blur" || ev_sv == "focusout") && target != GRAVITY_NODE_INVALID) {
        JSContext* ctx = vm->ctx;
        JSValue glob = JS_GetGlobalObject(ctx);
        JSValue el = make_element_js(ctx, target);
        if (JS_IsObject(el)) {
            JSValue fctor = JS_GetPropertyStr(ctx, glob, "FocusEvent");
            if (JS_IsFunction(ctx, fctor)) {
                JSValue init_obj = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, init_obj, "bubbles", JS_NewBool(ctx, ev_sv == "focusout"));
                JS_SetPropertyStr(ctx, init_obj, "composed", JS_TRUE);
                JS_SetPropertyStr(ctx, init_obj, "relatedTarget", JS_NULL);
                JSValueConst cargs[2] = {JS_NewString(ctx, event_name), init_obj};
                JSValue fe = JS_CallConstructor(ctx, fctor, 2, const_cast<JSValue*>(cargs));
                JS_FreeValue(ctx, const_cast<JSValue&>(cargs[0]));
                JS_FreeValue(ctx, init_obj);
                if (JS_IsObject(fe)) {
                    (void)JS_DefinePropertyValueStr(ctx, fe, "isTrusted", JS_TRUE, JS_PROP_ENUMERABLE);
                    JSValue de = JS_GetPropertyStr(ctx, el, "dispatchEvent");
                    if (JS_IsFunction(ctx, de)) {
                        JSValue dr = JS_Call(ctx, de, el, 1, &fe);
                        if (JS_IsException(dr)) record_js_exception(vm);
                        JS_FreeValue(ctx, dr);
                    }
                    JS_FreeValue(ctx, de);
                }
                JS_FreeValue(ctx, fe);
            }
            JS_FreeValue(ctx, fctor);
        }
        JS_FreeValue(ctx, el);
        JS_FreeValue(ctx, glob);
        pump_microtasks(vm);
        return GRAVITY_OK;
    }
    if (ev_sv == "load" || ev_sv == "pageshow" || ev_sv == "pagehide" || ev_sv == "DOMContentLoaded") {
        const bool is_pageshow = (ev_sv == "pageshow" || ev_sv == "pagehide");
        const bool is_pagehide = (ev_sv == "pagehide");
        const bool is_dcl = (ev_sv == "DOMContentLoaded");
        JSContext* ctx = vm->ctx;
        JSValue glob = JS_GetGlobalObject(ctx);
        if (is_pagehide) {
            JSValue afn = JS_GetPropertyStr(ctx, glob, "_gravityAbortNavs");
            if (JS_IsFunction(ctx, afn)) {
                JSValue ar = JS_Call(ctx, afn, glob, 0, nullptr);
                if (JS_IsException(ar)) record_js_exception(vm);
                JS_FreeValue(ctx, ar);
            }
            JS_FreeValue(ctx, afn);
        }
        JSValue ev_ctor = JS_GetPropertyStr(ctx, glob, is_pageshow ? "PageTransitionEvent" : "Event");
        JSValue targ = JS_GetPropertyStr(ctx, glob, "document");
        JSValue ev_obj = JS_UNDEFINED;
        if (JS_IsFunction(ctx, ev_ctor)) {
            JSValue init_obj = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, init_obj, "bubbles", JS_NewBool(ctx, is_pageshow || is_dcl));
            JS_SetPropertyStr(ctx, init_obj, "cancelable", JS_NewBool(ctx, is_pageshow));
            if (is_pageshow) JS_SetPropertyStr(ctx, init_obj, "persisted", JS_FALSE);
            JSValueConst cargs[2] = {JS_NewString(ctx, event_name), init_obj};
            ev_obj = JS_CallConstructor(ctx, ev_ctor, 2, const_cast<JSValue*>(cargs));
            JS_FreeValue(ctx, const_cast<JSValue&>(cargs[0]));
            JS_FreeValue(ctx, init_obj);
        }
        if (JS_IsObject(ev_obj)) {
            (void)JS_DefinePropertyValueStr(ctx, ev_obj, "isTrusted", JS_TRUE, JS_PROP_ENUMERABLE);
            JS_SetPropertyStr(ctx, ev_obj, "target", JS_DupValue(ctx, targ));
            JS_SetPropertyStr(ctx, ev_obj, "srcElement", JS_DupValue(ctx, targ));
            JS_SetPropertyStr(ctx, ev_obj, "currentTarget", JS_DupValue(ctx, glob));
            JSValue prev_cur_ev = JS_GetPropertyStr(ctx, glob, "_gravityCurEv");
            JS_SetPropertyStr(ctx, glob, "_gravityCurEv", JS_DupValue(ctx, ev_obj));
            JSValue wfn = JS_GetPropertyStr(ctx, glob, "_gravityDispatchWindow");
            if (JS_IsFunction(ctx, wfn)) {
                auto invoke_win_phase = [&](GravityEventPhase ph) {
                    JS_SetPropertyStr(ctx, ev_obj, "eventPhase",
                                      JS_NewInt32(ctx, static_cast<int32_t>(ph)));
                    JSValueConst args[3] = {
                        ev_obj, targ, JS_NewInt32(ctx, static_cast<int32_t>(ph))};
                    JSValue wr = JS_Call(ctx, wfn, glob, 3, const_cast<JSValue*>(args));
                    if (JS_IsException(wr)) record_js_exception(vm);
                    JS_FreeValue(ctx, wr);
                    JS_FreeValue(ctx, const_cast<JSValue&>(args[2]));
                };
                if (is_dcl) {
                    invoke_win_phase(GRAVITY_EVENT_CAPTURING);
                    invoke_win_phase(GRAVITY_EVENT_BUBBLING);
                } else {
                    invoke_win_phase(GRAVITY_EVENT_AT_TARGET);
                }
            }
            JS_FreeValue(ctx, wfn);
            JS_SetPropertyStr(ctx, glob, "_gravityCurEv", prev_cur_ev);
        }
        JS_FreeValue(ctx, ev_obj);
        JS_FreeValue(ctx, targ);
        JS_FreeValue(ctx, ev_ctor);
        JS_FreeValue(ctx, glob);
    }
    pump_microtasks(vm);
    return GRAVITY_OK;
}

void port_invoke_callback(void* raw_vm, uint32_t callback_id, double arg0, void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr) return;
    ScopedEvalBudget budget(vm);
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
    if (channel_kind == 0U && worker_id != 0U) {
        wobj = make_element_js(vm->ctx, static_cast<GravityNodeId>(worker_id));
    } else if (channel_kind == 1U) {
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

void port_upgrade_custom_element(void* raw_vm,
                                 GravityDocument* doc,
                                 GravityNodeId node,
                                 void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID) return;
    upgrade_node_if_custom(vm, doc, node);
}

extern "C" {

GravityQuickJsConfig gravity_script_quickjs_default_config(void) {
    GravityQuickJsConfig cfg{};
    cfg.allocator = nullptr;
    cfg.memory_limit_bytes = GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES;
    cfg.max_stack_size_bytes = GRAVITY_QUICKJS_DEFAULT_MAX_STACK_BYTES;
    cfg.enable_console_capture = true;
    cfg.eval_timeout_ms = GRAVITY_QUICKJS_DEFAULT_EVAL_TIMEOUT_MS;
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
    port.upgrade_custom_element = &port_upgrade_custom_element;
    port.dispatch_window_event = &port_dispatch_event;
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
