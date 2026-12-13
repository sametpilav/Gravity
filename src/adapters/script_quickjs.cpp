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
constexpr uint8_t kUtf8ContMask = 0xC0U;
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
    std::chrono::steady_clock::time_point eval_deadline{};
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

constexpr size_t kUtf8ContShift = 6U;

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

std::string decode_xml_text_entities(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0U; i < raw.size(); ++i) {
        if (raw[i] == '&') {
            const size_t semi = raw.find(';', i + 1U);
            if (semi != std::string_view::npos && semi - i <= 12U) {
                const std::string_view ent = raw.substr(i + 1U, semi - i - 1U);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    uint32_t cp = 0U;
                    bool valid = false;
                    if (ent.size() >= 2U && (ent[1] == 'x' || ent[1] == 'X')) {
                        for (size_t k = 2U; k < ent.size(); ++k) {
                            const char c = ent[k];
                            cp <<= 4U;
                            if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
                            else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(10 + c - 'a');
                            else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(10 + c - 'A');
                            else { valid = false; break; }
                            valid = true;
                        }
                    } else if (ent.size() >= 2U) {
                        valid = true;
                        for (size_t k = 1U; k < ent.size(); ++k) {
                            const char c = ent[k];
                            if (c < '0' || c > '9') { valid = false; break; }
                            cp = cp * 10U + static_cast<uint32_t>(c - '0');
                        }
                    }
                    if (valid && cp > 0U && cp <= 0x10FFFFU) {
                        if (cp <= 0x7FU) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp <= 0x7FFU) {
                            out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
                            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
                        } else if (cp <= 0xFFFFU) {
                            out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
                            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
                        } else {
                            out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
                            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
                            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
                        }
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

GravityNamespace xml_ns_from_uri_sv(std::string_view uri) noexcept {
    if (uri == "http://www.w3.org/1999/xhtml") return GRAVITY_NS_HTML;
    if (uri == "http://www.w3.org/2000/svg") return GRAVITY_NS_SVG;
    if (uri == "http://www.w3.org/1998/Math/MathML") return GRAVITY_NS_MATHML;
    if (uri == "http://www.w3.org/1999/xlink") return GRAVITY_NS_XLINK;
    if (uri == "http://www.w3.org/XML/1998/namespace") return GRAVITY_NS_XML;
    if (uri == "http://www.w3.org/2000/xmlns/") return GRAVITY_NS_XMLNS;
    return GRAVITY_NS_NONE;
}

bool parse_xml_into_doc(QuickJsVmState* vm, GravityDocument* doc, std::string_view xml, std::string_view mime) {
    if (doc == nullptr) return false;
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    struct XmlOpenEl {
        GravityNodeId node = GRAVITY_NODE_INVALID;
        std::string tag;
        GravityNamespace default_ns = GRAVITY_NS_NONE;
        std::vector<std::pair<std::string, GravityNamespace>> ns_map;
    };
    std::vector<XmlOpenEl> stack;
    GravityNamespace initial_ns = GRAVITY_NS_NONE;
    if (mime == "image/svg+xml") initial_ns = GRAVITY_NS_SVG;
    else if (mime == "application/xhtml+xml") initial_ns = GRAVITY_NS_HTML;
    stack.push_back({gravity_document_root(doc), {}, initial_ns, {{"xml", GRAVITY_NS_XML}, {"xmlns", GRAVITY_NS_XMLNS}}});

    auto lookup_pfx = [&](std::string_view pfx) -> GravityNamespace {
        for (size_t si = stack.size(); si > 0U; --si) {
            for (const auto& kv : stack[si - 1U].ns_map) {
                if (kv.first == pfx) return kv.second;
            }
        }
        return GRAVITY_NS_NONE;
    };

    size_t pos = 0U;
    bool malformed = false;
    while (pos < xml.size()) {
        if (xml[pos] != '<') {
            const size_t nxt = xml.find('<', pos);
            const size_t end = (nxt == std::string_view::npos) ? xml.size() : nxt;
            const std::string decoded = decode_xml_text_entities(xml.substr(pos, end - pos));
            if (stack.size() > 1U) {
                const GravityNodeId tn = gravity_dom_create_text(doc, decoded.data(), decoded.size());
                if (tn != GRAVITY_NODE_INVALID) (void)gravity_dom_append_child(doc, stack.back().node, tn);
            }
            pos = end;
            continue;
        }
        if (xml.substr(pos).starts_with("<!--")) {
            const size_t end = xml.find("-->", pos + 4U);
            if (end == std::string_view::npos) { malformed = true; break; }
            const std::string_view ctxt = xml.substr(pos + 4U, end - pos - 4U);
            const GravityNodeId cn = gravity_dom_create_comment(doc, ctxt.data(), ctxt.size());
            if (cn != GRAVITY_NODE_INVALID) (void)gravity_dom_append_child(doc, stack.back().node, cn);
            pos = end + 3U;
            continue;
        }
        if (xml.substr(pos).starts_with("<![CDATA[")) {
            const size_t end = xml.find("]]>", pos + 9U);
            if (end == std::string_view::npos || stack.size() <= 1U) { malformed = true; break; }
            const std::string_view cdata = xml.substr(pos + 9U, end - pos - 9U);
            const GravityNodeId cn = gravity_dom_create_text(doc, cdata.data(), cdata.size());
            if (cn != GRAVITY_NODE_INVALID) {
                (void)gravity_dom_append_child(doc, stack.back().node, cn);
                if (vm != nullptr) vm->cdata_nodes.insert(doc_node_key(doc, cn));
            }
            pos = end + 3U;
            continue;
        }
        if (xml.substr(pos).starts_with("<?")) {
            const size_t end = xml.find("?>", pos + 2U);
            if (end == std::string_view::npos) { malformed = true; break; }
            std::string_view body = xml.substr(pos + 2U, end - pos - 2U);
            size_t sp = 0U;
            while (sp < body.size() && body[sp] != ' ' && body[sp] != '\t' && body[sp] != '\r' && body[sp] != '\n') ++sp;
            const std::string_view target = body.substr(0U, sp);
            size_t dp = sp;
            while (dp < body.size() && (body[dp] == ' ' || body[dp] == '\t' || body[dp] == '\r' || body[dp] == '\n')) ++dp;
            const std::string_view dat = body.substr(dp);
            if (target != "xml" && target != "XML") {
                const GravityNodeId pin = gravity_dom_create_pi(doc, target.data(), target.size(), dat.data(), dat.size());
                if (pin != GRAVITY_NODE_INVALID) (void)gravity_dom_append_child(doc, stack.back().node, pin);
            }
            pos = end + 2U;
            continue;
        }
        if (xml.substr(pos).starts_with("<!DOCTYPE") || xml.substr(pos).starts_with("<!doctype")) {
            const size_t end = xml.find('>', pos + 9U);
            if (end == std::string_view::npos) { malformed = true; break; }
            std::string_view dbody = xml.substr(pos + 9U, end - pos - 9U);
            while (!dbody.empty() && (dbody.front() == ' ' || dbody.front() == '\t' || dbody.front() == '\r' || dbody.front() == '\n')) dbody.remove_prefix(1U);
            size_t nm_end = 0U;
            while (nm_end < dbody.size() && dbody[nm_end] != ' ' && dbody[nm_end] != '\t' && dbody[nm_end] != '[') ++nm_end;
            const std::string_view dname = dbody.substr(0U, nm_end);
            const GravityNodeId dn = gravity_dom_create_doctype(doc, {dname.data(), dname.size()}, {}, {}, false);
            if (dn != GRAVITY_NODE_INVALID) (void)gravity_dom_append_child(doc, gravity_document_root(doc), dn);
            pos = end + 1U;
            continue;
        }
        if (pos + 1U < xml.size() && xml[pos + 1U] == '/') {
            const size_t end = xml.find('>', pos + 2U);
            if (end == std::string_view::npos) { malformed = true; break; }
            std::string_view qn = xml.substr(pos + 2U, end - pos - 2U);
            while (!qn.empty() && (qn.back() == ' ' || qn.back() == '\t' || qn.back() == '\r' || qn.back() == '\n')) qn.remove_suffix(1U);
            if (stack.size() > 1U && stack.back().tag == qn) stack.pop_back();
            else { malformed = true; break; }
            pos = end + 1U;
            continue;
        }
        /* Open tag */
        size_t i = pos + 1U;
        while (i < xml.size() && xml[i] != ' ' && xml[i] != '\t' && xml[i] != '\r' &&
               xml[i] != '\n' && xml[i] != '/' && xml[i] != '>') {
            ++i;
        }
        if (i == pos + 1U || i >= xml.size()) { malformed = true; break; }
        const std::string_view qtag = xml.substr(pos + 1U, i - pos - 1U);
        struct ParsedXmlAttr { std::string qname; std::string val; };
        std::vector<ParsedXmlAttr> attrs;
        bool self_closing = false;
        while (i < xml.size()) {
            while (i < xml.size() && (xml[i] == ' ' || xml[i] == '\t' || xml[i] == '\r' || xml[i] == '\n')) ++i;
            if (i >= xml.size()) { malformed = true; break; }
            if (xml[i] == '/') {
                self_closing = true;
                ++i;
                while (i < xml.size() && xml[i] != '>') ++i;
                if (i >= xml.size()) malformed = true;
                else ++i;
                break;
            }
            if (xml[i] == '>') { ++i; break; }
            const size_t an_start = i;
            while (i < xml.size() && xml[i] != '=' && xml[i] != ' ' && xml[i] != '>' && xml[i] != '/') ++i;
            const std::string_view aname = xml.substr(an_start, i - an_start);
            while (i < xml.size() && (xml[i] == ' ' || xml[i] == '\t')) ++i;
            if (i < xml.size() && xml[i] == '=') {
                ++i;
                while (i < xml.size() && (xml[i] == ' ' || xml[i] == '\t')) ++i;
                if (i < xml.size() && (xml[i] == '"' || xml[i] == '\'')) {
                    const char q = xml[i++];
                    const size_t av_start = i;
                    while (i < xml.size() && xml[i] != q) ++i;
                    if (i >= xml.size()) { malformed = true; break; }
                    attrs.push_back({std::string(aname), decode_xml_text_entities(xml.substr(av_start, i - av_start))});
                    ++i;
                } else {
                    malformed = true;
                    break;
                }
            } else {
                malformed = true;
                break;
            }
        }
        if (malformed) break;
        GravityNamespace cur_def = stack.back().default_ns;
        std::vector<std::pair<std::string, GravityNamespace>> ns_map;
        for (const auto& pa : attrs) {
            if (pa.qname == "xmlns") cur_def = xml_ns_from_uri_sv(pa.val);
            else if (pa.qname.starts_with("xmlns:")) {
                ns_map.push_back({pa.qname.substr(6U), xml_ns_from_uri_sv(pa.val)});
            }
        }
        const size_t col = qtag.find(':');
        const std::string_view tlocal = (col != std::string_view::npos) ? qtag.substr(col + 1U) : qtag;
        GravityNamespace el_ns = cur_def;
        if (col != std::string_view::npos) {
            const std::string_view tpfx = qtag.substr(0U, col);
            el_ns = GRAVITY_NS_NONE;
            for (const auto& kv : ns_map) if (kv.first == tpfx) { el_ns = kv.second; break; }
            if (el_ns == GRAVITY_NS_NONE) el_ns = lookup_pfx(tpfx);
        }
        const GravityAtom ta = gravity_atom_intern(atoms, tlocal.data(), tlocal.size());
        const GravityNodeId el = gravity_dom_create_element(doc, el_ns, ta);
        if (el == GRAVITY_NODE_INVALID) { malformed = true; break; }
        for (const auto& pa : attrs) {
            const size_t acol = pa.qname.find(':');
            GravityNamespace ans = GRAVITY_NS_NONE;
            GravityAtom apfx = GRAVITY_ATOM_INVALID;
            std::string_view alocal = pa.qname;
            if (pa.qname == "xmlns") {
                ans = GRAVITY_NS_XMLNS;
            } else if (acol != std::string_view::npos) {
                const std::string_view p = pa.qname.substr(0U, acol);
                alocal = pa.qname.substr(acol + 1U);
                apfx = gravity_atom_intern(atoms, p.data(), p.size());
                if (p == "xmlns") ans = GRAVITY_NS_XMLNS;
                else if (p == "xml") ans = GRAVITY_NS_XML;
                else {
                    for (const auto& kv : ns_map) if (kv.first == p) { ans = kv.second; break; }
                    if (ans == GRAVITY_NS_NONE) ans = lookup_pfx(p);
                }
            }
            const GravityAtom aa = gravity_atom_intern(atoms, alocal.data(), alocal.size());
            (void)gravity_dom_element_set_attr(doc, el, ans, apfx, aa, pa.val.data(), pa.val.size());
        }
        (void)gravity_dom_append_child(doc, stack.back().node, el);
        if (!self_closing) {
            stack.push_back({el, std::string(qtag), cur_def, std::move(ns_map)});
        }
        pos = i;
    }
    if (malformed || stack.size() != 1U) {
        const GravityNodeId pe = gravity_dom_create_element(
            doc, GRAVITY_NS_HTML, gravity_atom_intern(atoms, "parsererror", 11U));
        if (pe != GRAVITY_NODE_INVALID) (void)gravity_dom_append_child(doc, gravity_document_root(doc), pe);
        return false;
    }
    return true;
}

GravityNodeId clone_subtree_into(QuickJsVmState* vm,
                                 const GravityDocument* src,
                                 GravityNodeId snode,
                                 GravityDocument* dst,
                                 bool deep) {
    if (src == nullptr || dst == nullptr || snode == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
    if (src == dst) {
        GravityNodeId out = GRAVITY_NODE_INVALID;
        if (gravity_dom_clone_node(dst, snode, deep, &out) == GRAVITY_OK) {
            if (vm != nullptr && is_cdata_node(vm, src, snode)) {
                vm->cdata_nodes.insert(doc_node_key(dst, out));
            }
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
    if (root_copy == GRAVITY_NODE_INVALID || !deep) return root_copy;
    std::vector<std::pair<GravityNodeId, GravityNodeId>> stk;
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
                stk.push_back({ch, cpy});
            }
        }
    }
    return root_copy;
}

void record_js_exception(QuickJsVmState* vm);
void report_uncaught_js_exception(QuickJsVmState* vm);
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

void maybe_run_inline_script(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId nid) {
    if (vm == nullptr || doc == nullptr || vm->destroying ||
        !is_executable_inline_script(doc, nid) || !is_node_connected_doc(doc, nid)) {
        return;
    }
    const DetachedNodeKey sk = doc_node_key(doc, nid);
    if (vm->started_scripts.contains(sk)) return;
    const std::string code = collect_child_text_content(doc, nid);
    if (code.empty()) return;
    vm->started_scripts.insert(sk);
    vm->script_exec_stack.push_back(nid);
    (void)eval_with_flags(vm, code.data(), code.size(), "<dynamic-script>", JS_EVAL_TYPE_GLOBAL);
    vm->script_exec_stack.pop_back();
}

void assign_element_proto(JSContext* ctx,
                          QuickJsVmState* vm,
                          GravityDocument* doc,
                          GravityNodeId node,
                          JSValue obj) {
    if (vm == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID) return;
    const GravityNodeKind nk = gravity_dom_node_kind(doc, node);
    if (nk != GRAVITY_NODE_ELEMENT) {
        JSValue p = JS_UNDEFINED;
        if (nk == GRAVITY_NODE_TEXT) {
            p = is_cdata_node(vm, doc, node) ? vm->cdata_proto : vm->text_proto;
        } else if (nk == GRAVITY_NODE_COMMENT) {
            p = vm->comment_proto;
        } else if (nk == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            p = vm->frag_proto;
        } else if (nk == GRAVITY_NODE_SHADOW_ROOT) {
            p = !JS_IsUndefined(vm->shadow_root_proto) ? vm->shadow_root_proto : vm->frag_proto;
        } else if (nk == GRAVITY_NODE_DOCUMENT_TYPE) {
            p = vm->doctype_proto;
        } else if (nk == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            p = vm->pi_proto;
        }
        if (!JS_IsUndefined(p)) (void)JS_SetPrototype(ctx, obj, p);
        return;
    }
    const GravityNamespace ns = gravity_dom_node_namespace(doc, node);
    if (ns == GRAVITY_NS_SVG) {
        if (!JS_IsUndefined(vm->svg_elem_proto)) (void)JS_SetPrototype(ctx, obj, vm->svg_elem_proto);
        return;
    }
    if (ns != GRAVITY_NS_HTML) {
        if (!JS_IsUndefined(vm->elem_proto)) (void)JS_SetPrototype(ctx, obj, vm->elem_proto);
        return;
    }
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    const std::string_view tag(sp.data != nullptr ? sp.data : "", sp.length);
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
        "data",       "datalist",   "dd",       "del",        "details",  "dfn",      "dialog",
        "div",        "dl",         "dt",       "em",         "embed",    "fieldset", "figcaption",
        "figure",     "footer",     "form",     "h1",         "h2",       "h3",       "h4",
        "h5",         "h6",         "head",     "header",     "hgroup",   "hr",       "html",
        "i",          "iframe",     "img",      "input",      "ins",      "kbd",      "label",
        "legend",     "li",         "link",     "main",       "map",      "mark",     "menu",
        "meta",       "meter",      "nav",      "noscript",   "object",   "ol",       "optgroup",
        "option",     "output",     "p",        "picture",    "pre",      "progress", "q",
        "rp",         "rt",         "ruby",     "s",          "samp",     "script",   "search",
        "section",    "select",     "slot",     "small",      "source",   "span",     "strong",
        "style",      "sub",        "summary",  "sup",        "table",    "tbody",    "td",
        "template",   "textarea",   "tfoot",    "th",         "thead",    "time",     "title",
        "tr",         "track",      "u",        "ul",         "var",      "video",    "wbr",
    };
    const bool known = std::binary_search(std::begin(kKnownHtmlTags), std::end(kKnownHtmlTags), tag);
    const bool maybe_custom = (!known && tag.find('-') != std::string_view::npos);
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

JSValue make_doc_node_js(JSContext* ctx,
                         GravityDocument* doc,
                         const std::shared_ptr<DetachedDocRc>& rc,
                         GravityNodeId node);

void upgrade_node_if_custom(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId node) {
    if (vm == nullptr || vm->ctx == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT ||
        vm->custom_elements.empty()) {
        return;
    }
    const DetachedNodeKey ukey{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc)), node};
    if (vm->upgraded_custom_nodes.contains(ukey)) return;
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    if (sp.data == nullptr || sp.length == 0U) return;
    std::string tag_low(sp.data, sp.length);
    for (char& ch : tag_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto it = vm->custom_elements.find(tag_low);
    if (it == vm->custom_elements.end()) return;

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
    } else {
        raw = JS_NewObjectClass(ctx, vm->element_class_id);
        if (JS_IsException(raw)) {
            record_js_exception(vm);
            return;
        }
        JS_SetOpaque(raw, encode_node_opaque(node));
        vm->custom_wrappers[node] = JS_DupValue(ctx, raw);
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

void notify_subtree_connection(QuickJsVmState* vm,
                               GravityDocument* doc,
                               GravityNodeId root_node,
                               bool connected) {
    if (vm == nullptr || doc == nullptr || root_node == GRAVITY_NODE_INVALID) {
        return;
    }
    std::vector<GravityNodeId> stk{root_node};
    std::vector<GravityNodeId> scripts_to_run;
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            if (!vm->custom_elements.empty()) {
                if (connected) upgrade_node_if_custom(vm, doc, nid);
                invoke_custom_reaction(
                    vm, nid, connected ? "connectedCallback" : "disconnectedCallback", 0, nullptr);
            }
            if (connected && gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML &&
                gravity_dom_node_local_name(doc, nid) == GRAVITY_ATOM_SCRIPT) {
                scripts_to_run.push_back(nid);
            }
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
    for (const GravityNodeId sn : scripts_to_run) {
        maybe_run_inline_script(vm, doc, sn);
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

void report_uncaught_js_exception(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr) return;
    JSContext* ctx = vm->ctx;
    JSValue exc = JS_GetException(ctx);
    const char* msg = JS_ToCString(ctx, exc);
    std::string msg_s = (msg != nullptr) ? std::string(msg) : std::string("Uncaught exception");
    if (msg != nullptr) JS_FreeCString(ctx, msg);
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue rfn = JS_GetPropertyStr(ctx, g, "_gravityReportError");
    if (JS_IsFunction(ctx, rfn)) {
        JSValueConst args[2] = {exc, JS_NewStringLen(ctx, msg_s.data(), msg_s.size())};
        JSValue rr = JS_Call(ctx, rfn, g, 2, const_cast<JSValue*>(args));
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
    if (node == gravity_document_root(doc) && vm != nullptr) {
        if (!rc) {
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
    if (!rc) return make_element_js(ctx, node);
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
    const bool name_wildcard = (qname == "*");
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
            const std::string_view nm(sp.data != nullptr ? sp.data : "", sp.length);
            bool match = true;
            if (use_ns) {
                if (!ns_wildcard && nns != target_ns) match = false;
                if (match && !name_wildcard && nm != qname) match = false;
            } else {
                if (!name_wildcard) {
                    if (nns == GRAVITY_NS_HTML) {
                        match = (nm.size() == qname.size()) &&
                                std::equal(nm.begin(), nm.end(), qname.begin(),
                                           [](char a, char b) {
                                               return std::tolower(static_cast<unsigned char>(a)) ==
                                                      std::tolower(static_cast<unsigned char>(b));
                                           });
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

bool is_html_ci_elem(const QuickJsVmState* vm, const GravityDocument* doc, GravityNodeId node) {
    return doc != nullptr && node != GRAVITY_NODE_INVALID &&
           gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT &&
           gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML &&
           (vm == nullptr || !is_detached_doc_xml(vm, doc));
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
            gravity_dom_element_remove_attr(doc, node, av.name);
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
        (doc != nullptr && ev->target != GRAVITY_NODE_INVALID &&
         gravity_dom_node_kind(doc, gravity_dom_tree_root(doc, ev->target)) == GRAVITY_NODE_SHADOW_ROOT);
    JSValue g_ev_hold = JS_GetGlobalObject(ctx);
    JSValue prev_cur_ev = JS_GetPropertyStr(ctx, g_ev_hold, "_gravityCurEv");
    JS_SetPropertyStr(ctx, g_ev_hold, "_gravityCurEv",
                      target_in_shadow ? JS_UNDEFINED : JS_DupValue(ctx, ev_obj));

    JSValueConst argv[1] = {ev_obj};
    JSValue ret = JS_UNDEFINED;
    if (JS_IsFunction(ctx, fn_dup)) {
        ret = JS_Call(ctx, fn_dup, cur_js, 1, argv);
    } else if (JS_IsObject(fn_dup)) {
        JSValue he = JS_GetPropertyStr(ctx, fn_dup, "handleEvent");
        if (JS_IsException(he)) {
            report_uncaught_js_exception(vm);
        } else if (JS_IsFunction(ctx, he)) {
            ret = JS_Call(ctx, he, fn_dup, 1, argv);
        } else {
            JSValue err_v = JS_ThrowTypeError(ctx, "EventListener.handleEvent is not a function");
            JS_FreeValue(ctx, err_v);
            report_uncaught_js_exception(vm);
        }
        JS_FreeValue(ctx, he);
    }
    JS_SetPropertyStr(ctx, g_ev_hold, "_gravityCurEv", prev_cur_ev);
    JS_FreeValue(ctx, g_ev_hold);
    if (JS_IsException(ret)) report_uncaught_js_exception(vm);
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
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_CLASS, s.data(), s.size());
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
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
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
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
        if (!rc && is_node_connected_doc(doc, node)) {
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
        while (true) {
            const GravityNodeId ch = gravity_dom_node_first_child(doc, tmp);
            if (ch == GRAVITY_NODE_INVALID) break;
            if (gravity_dom_insert_before(doc, parent, ch, node) == GRAVITY_OK) {
                inserted.push_back(ch);
            }
        }
        (void)gravity_dom_remove_child(doc, node);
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

JSValue js_elem_get_form(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    GravityNodeId f = gravity_dom_form_owner(doc, node);
    if (f == GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT &&
        gravity_dom_node_namespace(doc, node) == GRAVITY_NS_HTML) {
        const GravityAtom ln = gravity_dom_node_local_name(doc, node);
        const bool is_ctrl =
            (ln == GRAVITY_ATOM_BUTTON || ln == GRAVITY_ATOM_INPUT || ln == GRAVITY_ATOM_SELECT ||
             ln == GRAVITY_ATOM_TEXTAREA || ln == GRAVITY_ATOM_FIELDSET || ln == GRAVITY_ATOM_OBJECT ||
             ln == GRAVITY_ATOM_OUTPUT);
        if (is_ctrl) {
            GravityStrSpan fid{};
            if (elem_get_attr_ci(doc, node, "form", &fid) && fid.data != nullptr && fid.length > 0U) {
                const GravityNodeId doc_root = gravity_document_root(doc);
                const std::string_view wanted_id(fid.data, fid.length);
                if (gravity_dom_tree_root(doc, node) == doc_root) {
                    std::vector<GravityNodeId> stk{doc_root};
                    while (!stk.empty()) {
                        const GravityNodeId cand = stk.back();
                        stk.pop_back();
                        if (gravity_dom_node_kind(doc, cand) == GRAVITY_NODE_ELEMENT &&
                            gravity_dom_node_namespace(doc, cand) == GRAVITY_NS_HTML &&
                            gravity_dom_node_local_name(doc, cand) == GRAVITY_ATOM_FORM &&
                            gravity_dom_tree_root(doc, cand) == doc_root) {
                            GravityStrSpan cid{};
                            if (gravity_dom_element_get_attr(doc, cand, GRAVITY_ATOM_ATTR_ID, &cid) &&
                                std::string_view(cid.data, cid.length) == wanted_id) {
                                f = cand;
                                break;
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
            } else {
                for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
                     anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_node_parent(doc, anc)) {
                    if (gravity_dom_node_kind(doc, anc) == GRAVITY_NODE_ELEMENT &&
                        gravity_dom_node_namespace(doc, anc) == GRAVITY_NS_HTML &&
                        gravity_dom_node_local_name(doc, anc) == GRAVITY_ATOM_FORM) {
                        f = anc;
                        break;
                    }
                }
            }
        }
    }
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
    JS_SetPropertyStr(ctx, aobj, "nodeName", JS_NewStringLen(ctx, full_s.data(), full_s.size()));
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
    if (vm == nullptr || vm->host.get_iframe_document == nullptr) return JS_NULL;
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    GravityDocument* host_doc = get_host_doc(vm);
    if (node == GRAVITY_NODE_INVALID || !is_node_connected_doc(host_doc, node)) return JS_NULL;
    GravityDocument* sub_doc = vm->host.get_iframe_document(node, vm->host.host_ctx);
    if (sub_doc == nullptr) return JS_NULL;
    if (auto wit = vm->iframe_doc_wrappers.find(node); wit != vm->iframe_doc_wrappers.end()) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(wit->second, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr && dw->rc->doc != sub_doc) {
                dw->rc->doc = sub_doc;
                dw->rc->cache_id = ++vm->next_doc_cache_id;
            }
        }
        return JS_DupValue(ctx, wit->second);
    }
    auto rc = std::make_shared<DetachedDocRc>();
    rc->doc = sub_doc;
    rc->owns = false;
    rc->cache_id = ++vm->next_doc_cache_id;
    JSValue d = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
    if (JS_IsException(d)) return d;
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

JSValue js_elem_set_attribute_ns(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "setAttributeNS requires 3 arguments");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNamespace ns = parse_ns_uri(ctx, argv[0]);
    const std::string ns_str = (JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) ? std::string{} : js_to_std_string(ctx, argv[0]);
    const std::string qname = js_to_std_string(ctx, argv[1]);
    const std::string val = js_to_std_string(ctx, argv[2]);
    const size_t col = qname.find(':');
    const std::string pfx = (col != std::string::npos) ? qname.substr(0U, col) : std::string{};
    const std::string local = (col != std::string::npos) ? qname.substr(col + 1U) : qname;
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom pfx_a = pfx.empty() ? GRAVITY_ATOM_INVALID : gravity_atom_intern(atoms, pfx.data(), pfx.size());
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
        (void)gravity_dom_element_remove_attr(doc, node, av.name);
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
    JSValue lnv = JS_GetPropertyStr(ctx, argv[0], "localName");
    JSValue nsv = JS_GetPropertyStr(ctx, argv[0], "namespaceURI");
    const std::string local = js_to_std_string(ctx, lnv);
    const GravityNamespace ns = parse_ns_uri(ctx, nsv);
    JS_FreeValue(ctx, lnv); JS_FreeValue(ctx, nsv);
    GravityAttrView av{};
    if (!find_attr_view_ns(doc, node, ns, local, &av)) {
        return throw_dom_exception(ctx, "NotFoundError", "Attr not found on element");
    }
    (void)gravity_dom_element_remove_attr(doc, node, av.name);
    JS_SetPropertyStr(ctx, argv[0], "ownerElement", JS_NULL);
    return JS_DupValue(ctx, argv[0]);
}

bool adopt_node_across_docs(QuickJsVmState* vm,
                            JSContext* ctx,
                            JSValueConst node_js,
                            GravityDocument* src_doc,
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
    const GravityNodeId moved = clone_subtree_into(vm, src_doc, src_node, dst_doc, true);
    if (moved == GRAVITY_NODE_INVALID) return false;
    if (auto* ew = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(node_js, vm->detached_elem_class_id))) {
        if (dst_rc != nullptr) {
            ew->rc = dst_rc;
        } else {
            auto host_rc = std::make_shared<DetachedDocRc>();
            host_rc->doc = dst_doc;
            host_rc->owns = false;
            host_rc->is_xml = false;
            host_rc->cache_id = 0ULL;
            ew->rc = std::move(host_rc);
        }
        ew->node = moved;
    } else if (JS_GetOpaque(node_js, vm->element_class_id) != nullptr) {
        std::shared_ptr<DetachedDocRc> target_rc = dst_rc;
        if (!target_rc) {
            target_rc = std::make_shared<DetachedDocRc>();
            target_rc->doc = dst_doc;
            target_rc->owns = false;
            target_rc->is_xml = false;
            target_rc->cache_id = 0ULL;
        }
        vm->adopted_host_elems[JS_VALUE_GET_PTR(node_js)] = {std::move(target_rc), moved};
    }
    (void)ctx;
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
    if (doc != cdoc && !adopt_node_across_docs(vm, ctx, argv[0], cdoc, child, doc, rc, &child)) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
    }
    const bool was_conn = !rc && is_node_connected_doc(doc, child);
    std::vector<GravityNodeId> frag_kids;
    if (!rc && gravity_dom_node_kind(doc, child) == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
        for (GravityNodeId fc = gravity_dom_node_first_child(doc, child);
             fc != GRAVITY_NODE_INVALID;
             fc = gravity_dom_node_next_sibling(doc, fc)) {
            frag_kids.push_back(fc);
        }
    }
    if (gravity_dom_append_child(doc, parent, child) != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (!rc) {
        maybe_run_inline_script(vm, doc, parent);
        if (!was_conn && is_node_connected_doc(doc, parent)) {
            if (!frag_kids.empty()) {
                for (const GravityNodeId fc : frag_kids) notify_subtree_connection(vm, doc, fc, true);
            } else {
                notify_subtree_connection(vm, doc, child, true);
            }
        }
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
    if (argc < 1) return JS_ThrowTypeError(ctx, "insertBefore requires at least 1 argument");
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
    const GravityNodeKind pk = gravity_dom_node_kind(doc, parent);
    if (pk != GRAVITY_NODE_DOCUMENT && pk != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        pk != GRAVITY_NODE_SHADOW_ROOT && pk != GRAVITY_NODE_ELEMENT) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Parent cannot contain children");
    }
    if (doc == cdoc && (child == parent || gravity_dom_contains(doc, child, parent))) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Ancestor cannot be inserted into descendant");
    }
    GravityNodeId ref = GRAVITY_NODE_INVALID;
    if (argc >= 2 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        GravityDocument* rdoc = nullptr;
        ref = resolve_doc_node(vm, argv[1], &rdoc);
        if (rdoc != doc || ref == GRAVITY_NODE_INVALID || gravity_dom_node_parent(doc, ref) != parent) {
            return throw_dom_exception(ctx, "NotFoundError", "Reference node is not a child");
        }
    }
    if (doc != cdoc && !adopt_node_across_docs(vm, ctx, argv[0], cdoc, child, doc, rc, &child)) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
    }
    const bool was_conn = !rc && is_node_connected_doc(doc, child);
    std::vector<GravityNodeId> frag_kids;
    if (!rc && gravity_dom_node_kind(doc, child) == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
        for (GravityNodeId fc = gravity_dom_node_first_child(doc, child);
             fc != GRAVITY_NODE_INVALID;
             fc = gravity_dom_node_next_sibling(doc, fc)) {
            frag_kids.push_back(fc);
        }
    }
    if (gravity_dom_insert_before(doc, parent, child, ref) != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (!rc) {
        maybe_run_inline_script(vm, doc, parent);
        if (!was_conn && is_node_connected_doc(doc, parent)) {
            if (!frag_kids.empty()) {
                for (const GravityNodeId fc : frag_kids) notify_subtree_connection(vm, doc, fc, true);
            } else {
                notify_subtree_connection(vm, doc, child, true);
            }
        }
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
    if (doc != ncdoc && !adopt_node_across_docs(vm, ctx, argv[0], ncdoc, nc, doc, rc, &nc)) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Failed cross-document adopt");
    }
    const bool old_conn = !rc && is_node_connected_doc(doc, oc);
    const bool new_conn = !rc && is_node_connected_doc(doc, nc);
    if (gravity_dom_replace_child(doc, parent, nc, oc) != GRAVITY_OK) {
        return throw_dom_exception(ctx, "HierarchyRequestError", "Invalid parent/child hierarchy");
    }
    if (old_conn) notify_subtree_connection(vm, doc, oc, false);
    if (!rc && !new_conn && is_node_connected_doc(doc, nc)) {
        notify_subtree_connection(vm, doc, nc, true);
    }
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
        if (doc != ndoc && !adopt_node_across_docs(vm, ctx, iv, ndoc, nid, doc, rc, &nid)) {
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
        for (GravityNodeId c = gravity_dom_node_first_child(doc, parent);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            notify_subtree_connection(vm, doc, c, true);
        }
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
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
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
                    const GravityStrSpan asp = gravity_dom_node_text(doc, adj);
                    if (asp.length > 0U && asp.data != nullptr) {
                        (void)gravity_dom_character_data_append(doc, ch, asp.data, asp.length);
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
    if (!rc) {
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
    if (doc != cdoc && !adopt_node_across_docs(vm, ctx, argv[1], cdoc, el, doc, rc, &el)) {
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
    const bool hit = gravity_css_selector_matches(sel, doc, node);
    gravity_css_selector_destroy(sel);
    return JS_NewBool(ctx, hit);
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

JSValue js_elem_zero_metric(JSContext* ctx, JSValueConst, int, JSValueConst*) {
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

JSValue js_elem_scroll_into_view(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm != nullptr && n != GRAVITY_NODE_INVALID && vm->host.get_bounding_rect != nullptr &&
        vm->host.scroll_element != nullptr) {
        float r[4]{};
        if (vm->host.get_bounding_rect(n, r, vm->host.host_ctx)) {
            float sx = 0.0F, sy = std::max(0.0F, r[1]);
            (void)vm->host.scroll_element(GRAVITY_NODE_INVALID, true, &sx, &sy, vm->host.host_ctx);
        }
    }
    return JS_UNDEFINED;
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
                                   bool once) {
    if (vm == nullptr || target == GRAVITY_NODE_INVALID ||
        (!JS_IsFunction(vm->ctx, fn) && !JS_IsObject(fn)) ||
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
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)register_js_listener(vm, node, js_to_std_string(ctx, argv[0]), argv[1], cap, once);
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
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)once;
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
        return JS_ThrowTypeError(ctx, "dispatchEvent argument must be Event");
    }
    ev.type = type_buf.data();
    ev.type_len = type_buf.size();

    JSValue global_obj = JS_GetGlobalObject(ctx);
    JSValue prev_win_event = JS_GetPropertyStr(ctx, global_obj, "_gravityCurEv");
    if (ev_is_obj) {
        JSValue stv = JS_GetPropertyStr(ctx, argv[0], "_stopped");
        ev.propagation_stopped = JS_ToBool(ctx, stv) > 0;
        JS_FreeValue(ctx, stv);
        JSValue siv = JS_GetPropertyStr(ctx, argv[0], "_stopped_imm");
        ev.stop_immediate_propagation = JS_ToBool(ctx, siv) > 0;
        JS_FreeValue(ctx, siv);
        if (ev.stop_immediate_propagation) ev.propagation_stopped = true;
        JS_SetPropertyStr(ctx, global_obj, "_gravityCurEv", JS_DupValue(ctx, argv[0]));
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
    JS_SetPropertyStr(ctx, global_obj, "_gravityCurEv", prev_win_event);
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
JSValue js_native_set_inline_style(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, argv[0], &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const std::string prop = js_to_std_string(ctx, argv[1]);
    const std::string val = js_to_std_string(ctx, argv[2]);
    std::string prio = (argc >= 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3]))
                           ? js_to_std_string(ctx, argv[3])
                           : std::string{};
    for (char& ch : prio) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (prop == "css-text" || prop == "cssText") {
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_STYLE, val.data(), val.size());
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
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
        if (prio == "important") validated_val.append(" !important");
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
                if (k.size() == prop.size() &&
                    std::equal(k.begin(), k.end(), prop.begin(), [](char a, char b) {
                        return std::tolower(static_cast<unsigned char>(a)) ==
                               std::tolower(static_cast<unsigned char>(b));
                    })) {
                    drop = true;
                }
            }
            if (!drop) {
                while (!decl.empty() && std::isspace(static_cast<unsigned char>(decl.front()))) decl.remove_prefix(1U);
                if (!decl.empty()) {
                    style_str.append(decl);
                    style_str.push_back(';');
                }
            }
            pos = semi + 1U;
        }
    }
    if (!prop.empty() && !validated_val.empty()) {
        style_str.append(prop);
        style_str.push_back(':');
        style_str.append(validated_val);
        style_str.push_back(';');
    }
    gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                 GRAVITY_ATOM_ATTR_STYLE, style_str.data(), style_str.size());
    gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
    return JS_UNDEFINED;
}

JSValue js_native_css_supports_prop(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_FALSE;
    const std::string p = js_to_std_string(ctx, argv[0]);
    const std::string v = js_to_std_string(ctx, argv[1]);
    return JS_NewBool(ctx, gravity_css_supports_property_value(p.data(), p.size(), v.data(), v.size()));
}

JSValue js_native_css_supports_cond(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    const std::string c = js_to_std_string(ctx, argv[0]);
    return JS_NewBool(ctx, gravity_css_supports_condition(c.data(), c.size()));
}

JSValue js_native_canonicalize_selector(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    const std::string s = js_to_std_string(ctx, argv[0]);
    std::vector<char> buf(std::max<size_t>(s.size() * 2U + 64U, 256U), '\0');
    size_t out_len = 0U;
    GravityStatus st = gravity_css_canonicalize_selector(s.data(), s.size(), buf.data(), buf.size(), &out_len);
    if (st == GRAVITY_ERR_OVERFLOW && out_len < kComputedStyleBufSize) {
        buf.resize(out_len + 1U, '\0');
        st = gravity_css_canonicalize_selector(s.data(), s.size(), buf.data(), buf.size(), &out_len);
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
    if (!is_xml && a == GRAVITY_ATOM_TEMPLATE && el != GRAVITY_NODE_INVALID) {
        (void)gravity_dom_set_template_content(doc, el, gravity_dom_create_fragment(doc));
    }
    if (!rc) upgrade_node_if_custom(vm, doc, el);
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
    GravityDocument* src_doc = nullptr;
    const GravityNodeId src_node = resolve_doc_node(vm, argv[0], &src_doc);
    if (dst_doc == nullptr || src_doc == nullptr || src_node == GRAVITY_NODE_INVALID ||
        src_node == gravity_document_root(src_doc)) {
        return throw_dom_exception(ctx, "NotSupportedError", "Cannot adopt Document node");
    }
    if (src_doc == dst_doc) {
        (void)gravity_dom_remove_child(src_doc, src_node);
        return JS_DupValue(ctx, argv[0]);
    }
    GravityNodeId adopted = GRAVITY_NODE_INVALID;
    if (!adopt_node_across_docs(vm, ctx, argv[0], src_doc, src_node, dst_doc, dst_rc, &adopted)) {
        return JS_NULL;
    }
    return make_doc_node_js(ctx, dst_doc, dst_rc, adopted);
}

bool validate_xml_ncname(std::string_view s) noexcept {
    if (s.empty()) return false;
    auto is_ascii_start = [](unsigned char c) noexcept {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    };
    auto is_ascii_cont = [&](unsigned char c) noexcept {
        return is_ascii_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
    };
    for (size_t i = 0U; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == ':' || c <= 0x20U) return false;
        if (c < 0x80U) {
            if (i == 0U ? !is_ascii_start(c) : !is_ascii_cont(c)) return false;
        }
    }
    return true;
}

bool validate_qname_and_ns(JSContext* ctx,
                           std::string_view ns_str,
                           std::string_view qname,
                           std::string* out_pfx,
                           std::string* out_local,
                           JSValue* out_err) {
    if (qname.empty()) {
        *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Empty qualifiedName");
        return false;
    }
    for (const unsigned char ch : qname) {
        if (ch == '\0' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' ||
            ch == '<' || ch == '>' || ch == '/' || ch == '=' || ch == '&' || ch == ';' ||
            ch == '"' || ch == '\'' || ch == '@' || ch == '*' || ch == '[' || ch == ']') {
            *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Invalid character in qualifiedName");
            return false;
        }
    }
    const size_t colon = qname.find(':');
    const size_t second_colon = (colon != std::string_view::npos) ? qname.find(':', colon + 1U) : std::string_view::npos;
    if (second_colon != std::string_view::npos) {
        *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Multiple colons in qualifiedName");
        return false;
    }
    std::string pfx;
    std::string local;
    if (colon != std::string_view::npos) {
        pfx = std::string(qname.substr(0U, colon));
        local = std::string(qname.substr(colon + 1U));
        if (!validate_xml_ncname(pfx) || !validate_xml_ncname(local)) {
            *out_err = throw_dom_exception(ctx, "InvalidCharacterError", "Invalid XML QName");
            return false;
        }
    } else {
        local = std::string(qname);
        if (!validate_xml_ncname(local)) {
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
    const std::string qname = JS_IsNull(argv[1]) ? std::string{} : js_to_std_string(ctx, argv[1]);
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
        if (!pfx.empty()) vm->elem_prefixes.emplace(dk, pfx);
    }
    if (ns == GRAVITY_NS_HTML && a == GRAVITY_ATOM_TEMPLATE && el != GRAVITY_NODE_INVALID) {
        (void)gravity_dom_set_template_content(doc, el, gravity_dom_create_fragment(doc));
    }
    if (!rc && ns == GRAVITY_NS_HTML) upgrade_node_if_custom(vm, doc, el);
    return make_doc_node_js(ctx, doc, rc, el);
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
            vm->upgraded_custom_nodes.insert(
                DetachedNodeKey{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc)), el});
            return raw;
        }
    }
    return JS_NULL;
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
        GravityDocument* xdoc = gravity_document_create(
            vm != nullptr && vm->adapter != nullptr ? vm->adapter->allocator : nullptr, 0U);
        if (xdoc == nullptr) return JS_NULL;
        (void)parse_xml_into_doc(vm, xdoc, src, mime);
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
    return make_doc_node_js(ctx, doc, rc, gravity_dom_create_text(doc, s.data(), s.size()));
}

JSValue js_doc_create_comment(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::shared_ptr<DetachedDocRc> rc;
    GravityDocument* doc = resolve_this_doc(vm, this_val, &rc);
    if (doc == nullptr) return JS_NULL;
    const std::string s = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    return make_doc_node_js(ctx, doc, rc, gravity_dom_create_comment(doc, s.data(), s.size()));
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
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)register_js_listener(vm, gravity_document_root(doc), js_to_std_string(ctx, argv[0]), argv[1], cap, once);
    return JS_UNDEFINED;
}

JSValue js_doc_remove_event_listener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_UNDEFINED;
    const GravityNodeId root = gravity_document_root(doc);
    const std::string t = js_to_std_string(ctx, argv[0]);
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)once;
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
            if (dw->iframe_node != GRAVITY_NODE_INVALID && dw->rc != nullptr && !dw->rc->owns) {
                JSValue el = make_element_js(ctx, dw->iframe_node);
                if (!JS_IsNull(el) && !JS_IsException(el)) {
                    JSValue cw = JS_GetPropertyStr(ctx, el, "contentWindow");
                    JS_FreeValue(ctx, el);
                    if (JS_IsObject(cw)) return cw;
                    JS_FreeValue(ctx, cw);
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
    GravityDocument* elem_doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, argv[0], &elem_doc);
    std::string_view css_view;
    if (vm != nullptr && node != GRAVITY_NODE_INVALID) {
        if (vm->cs_buf.size() < kComputedStyleBufSize) vm->cs_buf.assign(kComputedStyleBufSize, '\0');
        size_t out_len = 0U;
        auto query_cs = [&]() -> bool {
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
    if (vm != nullptr && JS_IsFunction(ctx, vm->make_computed_style_fn)) {
        JSValue s_val = JS_NewStringLen(ctx, css_view.data() ? css_view.data() : "", css_view.size());
        JSValue fn_argv[2] = {s_val, argv[0]};
        JSValue res = JS_Call(ctx, vm->make_computed_style_fn, JS_UNDEFINED, 2, fn_argv);
        JS_FreeValue(ctx, s_val);
        if (!JS_IsException(res)) return res;
        JS_FreeValue(ctx, res);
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
        JS_SetPropertyStr(jctx, r, "attributeNamespace", JS_NULL);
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
        if (JS_IsException(res)) report_uncaught_js_exception(w->vm);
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
        (void)gravity_dom_mutation_observer_observe(mw->obs, tn, init);
        return JS_UNDEFINED;
    };
    auto mo_dis = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* mw = static_cast<JsMutationObserverWrap*>(JS_GetOpaque(tv, vm2->mo_class_id));
        if (mw != nullptr && mw->obs != nullptr) gravity_dom_mutation_observer_disconnect(mw->obs);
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
    def_prop(proto, "clientLeft", &js_elem_zero_metric, nullptr);
    def_prop(proto, "clientTop", &js_elem_zero_metric, nullptr);
    def_prop(proto, "clientWidth", &js_elem_offset_width, nullptr);
    def_prop(proto, "clientHeight", &js_elem_offset_height, nullptr);
    JS_SetPropertyStr(ctx, proto, "scrollIntoView", JS_NewCFunction(ctx, &js_elem_scroll_into_view, "scrollIntoView", 1));
    def_prop(proto, "scrollLeft", &js_elem_get_scroll_left, &js_elem_set_scroll_left);
    def_prop(proto, "scrollTop", &js_elem_get_scroll_top, &js_elem_set_scroll_top);
    def_prop(proto, "scrollWidth", &js_elem_offset_width, nullptr);
    def_prop(proto, "scrollHeight", &js_elem_offset_height, nullptr);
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
    JS_SetPropertyStr(ctx, global, "_gravityCssSupportsProp", JS_NewCFunction(ctx, &js_native_css_supports_prop, "_gravityCssSupportsProp", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCssSupportsCond", JS_NewCFunction(ctx, &js_native_css_supports_cond, "_gravityCssSupportsCond", 1));
    JS_SetPropertyStr(ctx, global, "_gravityCanonicalizeSelector", JS_NewCFunction(ctx, &js_native_canonicalize_selector, "_gravityCanonicalizeSelector", 1));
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
    JS_SetPropertyStr(ctx, global, "getComputedStyle", JS_NewCFunction(ctx, &js_get_computed_style, "getComputedStyle", 1));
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
    JS_SetPropertyStr(ctx, global, "customElements", ce_obj);
    JS_SetPropertyStr(ctx, global, "_gravityAllocCustom", JS_NewCFunction(ctx, &js_custom_el_alloc_for_tag, "_gravityAllocCustom", 1));
    JS_SetPropertyStr(ctx, global, "_gravityNewDocument", JS_NewCFunction(ctx, &js_native_new_document, "_gravityNewDocument", 2));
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

    JS_SetPropertyStr(ctx, global, "_gravityNodeRect", JS_NewCFunction(ctx, native_node_rect, "_gravityNodeRect", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySetTopLayer", JS_NewCFunction(ctx, native_set_top_layer, "_gravitySetTopLayer", 2));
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
        "(function(ep, ddProto, setS, te, td){\n"
        "  const toKebab = k => { const s = String(k); return s.startsWith('--') ? s : s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()); };\n"
        "  const camelCache = new Map();\n"
        "  const kebabProp = p => { const s = String(p); if (s.startsWith('--')) return s; let c = camelCache.get(s); if (c === undefined) { c = s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()); camelCache.set(s, c); } return c; };\n"
        "  globalThis._gravityMakeCS = function(rawCss, targetEl) {\n"
        "    let map = null, keys = null;\n"
        "    const ensure = () => {\n"
        "      if (map) return;\n"
        "      map = new Map(); keys = [];\n"
        "      const parts = String(rawCss || '').split(';');\n"
        "      for (let i = 0; i < parts.length; i++) {\n"
        "        const part = parts[i]; const col = part.indexOf(':'); if (col < 0) continue;\n"
        "        const k = part.slice(0, col).trim(); if (!k) continue;\n"
        "        const v = part.slice(col + 1).trim();\n"
        "        if (!map.has(k)) keys.push(k);\n"
        "        map.set(k, v);\n"
        "      }\n"
        "      if (targetEl && globalThis._gravityOverlayCS) globalThis._gravityOverlayCS(targetEl, map, keys);\n"
        "    };\n"
        "    const gpv = k => { ensure(); const pk = kebabProp(k); return map.has(pk) ? map.get(pk) : ''; };\n"
        "    return new Proxy({}, {\n"
        "      get(_, p) {\n"
        "        if (p === Symbol.iterator) return function*(){ ensure(); for(let i=0;i<keys.length;i++) yield keys[i]; };\n"
        "        if (typeof p === 'symbol') return undefined;\n"
        "        if (p === 'getPropertyValue') return gpv;\n"
        "        if (p === 'getPropertyPriority') return () => '';\n"
        "        if (p === 'cssText') return String(rawCss || '');\n"
        "        if (p === 'length') { ensure(); return keys.length; }\n"
        "        if (p === 'item') return idx => { ensure(); const i = idx | 0; return (i >= 0 && i < keys.length) ? keys[i] : ''; };\n"
        "        if (p === 'setProperty' || p === 'removeProperty') return () => { throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError'); };\n"
        "        ensure(); const pk = kebabProp(p); return map.has(pk) ? map.get(pk) : '';\n"
        "      },\n"
        "      has(_, p) { if (typeof p === 'symbol') return false; if (p === 'cssText' || p === 'length' || p === 'item' || p === 'getPropertyValue' || p === 'getPropertyPriority') return true; ensure(); return map.has(kebabProp(p)); },\n"
        "      ownKeys() { ensure(); return keys.slice(); },\n"
        "      getOwnPropertyDescriptor(_, p) { ensure(); const pk = kebabProp(p); if (map.has(pk)) return { value: map.get(pk), writable: false, enumerable: true, configurable: true }; return undefined; }\n"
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
        "    for (const part of parts) { const c = part.indexOf(':'); if (c < 0) continue; const k = part.slice(0,c).trim().toLowerCase(); const [v, p] = stripImp(part.slice(c+1).trim()); if (k) { m.set(k, v); pr.set(k, p); } }\n"
        "    return [m, pr];\n"
        "  };\n"
        "  const splitSlash = v => { const out=[]; let d=0, q=0, cur=''; for(let i=0;i<v.length;i++){ const ch=v[i]; if(q){ cur+=ch; if(ch===q&&v[i-1]!=='\\\\') q=0; } else if(ch==='\"'||ch==='\\''){ q=ch; cur+=ch; } else if(ch==='('||ch==='['){ d++; cur+=ch; } else if((ch===')'||ch===']')&&d>0){ d--; cur+=ch; } else if(ch==='/'&&d===0){ out.push(cur.trim()); cur=''; } else cur+=ch; } out.push(cur.trim()); return out; };\n"
        "  const isGridIdentOnly = v => !!v && v!=='auto' && !/^-?\\d/.test(v) && !/^span\\b/i.test(v);\n"
        "  const canonGridSide = v => { const t = v ? v.replace(/\\s+/g,' ').trim() : 'auto'; const m = t.match(/^span\\s+1\\s+(.+)$/i); return (m && isGridIdentOnly(m[1])) ? ('span ' + m[1]) : t; };\n"
        "  const canonGridPair = (a, b) => {\n"
        "    a = canonGridSide(a); b = canonGridSide(b);\n"
        "    if (b === 'auto') return a;\n"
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
        "  const getDecl = (s, prop) => {\n"
        "    const pk = toKebab(prop).toLowerCase();\n"
        "    const [m] = parseDeclsMap(s);\n"
        "    if (pk === 'grid-column') {\n"
        "      if (m.has('grid-column')) return canonGridPair(...(splitSlash(m.get('grid-column')).concat(['auto']).slice(0,2)));\n"
        "      if (m.has('grid-column-start') || m.has('grid-column-end')) return canonGridPair(m.get('grid-column-start')||'auto', m.get('grid-column-end')||'auto');\n"
        "      if (m.has('grid-area')) { const p = splitSlash(m.get('grid-area')); const rs=p[0]||'auto', cs=p[1]||(isGridIdentOnly(rs)?rs:'auto'), ce=p[3]||(isGridIdentOnly(cs)?cs:'auto'); return canonGridPair(cs, ce); }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid-row') {\n"
        "      if (m.has('grid-row')) return canonGridPair(...(splitSlash(m.get('grid-row')).concat(['auto']).slice(0,2)));\n"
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
        "    }\n"
        "    if (pk === 'grid-template') {\n"
        "      if (m.has('grid-template')) { const gt = m.get('grid-template'); const sl = splitSlash(gt); if (sl.length === 2 && sl[0] === 'none' && sl[1] === 'none') return 'none'; return gt; }\n"
        "      return '';\n"
        "    }\n"
        "    if (pk === 'grid') {\n"
        "      if (m.has('grid')) { const g = m.get('grid'); const sl = splitSlash(g); if (sl.length === 2 && sl[0] === 'none' && sl[1] === 'none') return 'none'; return g; }\n"
        "      return '';\n"
        "    }\n"
        "    return m.has(pk) ? m.get(pk) : '';\n"
        "  };\n"
        "  const getPrio = (s, prop) => {\n"
        "    const pk = toKebab(prop).toLowerCase();\n"
        "    const [, pr] = parseDeclsMap(s); return pr.has(pk) ? pr.get(pk) : '';\n"
        "  };\n"
        "  const SH_CLEAR = {\n"
        "    'grid-column':['grid-column-start','grid-column-end'],\n"
        "    'grid-row':['grid-row-start','grid-row-end'],\n"
        "    'grid-area':['grid-row-start','grid-column-start','grid-row-end','grid-column-end','grid-row','grid-column'],\n"
        "    'grid-template':['grid-template-rows','grid-template-columns','grid-template-areas'],\n"
        "    'grid':['grid-template-rows','grid-template-columns','grid-template-areas','grid-auto-rows','grid-auto-columns','grid-auto-flow','grid-template'],\n"
        "    'flex':['flex-grow','flex-shrink','flex-basis'],\n"
        "    'flex-flow':['flex-direction','flex-wrap'],\n"
        "    'gap':['row-gap','column-gap'],\n"
        "    'overflow':['overflow-x','overflow-y'],\n"
        "    'place-content':['align-content','justify-content'],\n"
        "    'place-items':['align-items','justify-items'],\n"
        "    'place-self':['align-self','justify-self']\n"
        "  };\n"
        "  const setStyleVal = (el, k, vv, pr) => {\n"
        "    const lk = String(k||'').toLowerCase();\n"
        "    if (globalThis._gravityOnStyleSet) globalThis._gravityOnStyleSet(el, lk, vv);\n"
        "    if (SH_CLEAR[lk]) { for (const lh of SH_CLEAR[lk]) setS(el, lh, '', ''); }\n"
        "    if (lk === 'grid-column-start' || lk === 'grid-column-end') setS(el, 'grid-column', '', '');\n"
        "    if (lk === 'grid-row-start' || lk === 'grid-row-end') setS(el, 'grid-row', '', '');\n"
        "    setS(el, lk, vv, pr);\n"
        "  };\n"
        "  Object.defineProperty(ep, 'style', {\n"
        "    get(){ const el = this; return new Proxy({}, {\n"
        "      set(_, p, v){ if(p==='cssText'){ el.setAttribute('style', v==null?'':String(v)); } else { const [vv, pr] = stripImp(v==null?'':String(v)); setStyleVal(el, toKebab(p), vv, pr); } return true; },\n"
        "      get(_, p){\n"
        "        if (p === 'cssText') return el.getAttribute('style') || '';\n"
        "        if (p === 'setProperty') return (k,v,pr='')=>setStyleVal(el, toKebab(k), v==null?'':String(v), pr==null?'':String(pr));\n"
        "        if (p === 'getPropertyValue') return k => getDecl(el.getAttribute('style')||'', k);\n"
        "        if (p === 'getPropertyPriority') return k => getPrio(el.getAttribute('style')||'', k);\n"
        "        if (p === 'removeProperty') return k => { const prev = getDecl(el.getAttribute('style')||'', k); setStyleVal(el, toKebab(k), '', ''); return prev; };\n"
        "        return getDecl(el.getAttribute('style')||'', String(p));\n"
        "      }\n"
        "    }); },\n"
        "    set(v){ this.setAttribute('style', v==null?'':String(v)); },\n"
        "    configurable: true\n"
        "  });\n"
        "  Object.defineProperty(ep, 'dataset', { get(){ const el = this; return new Proxy({}, {\n"
        "    set(_, p, v){ el.setAttribute('data-' + toKebab(p), String(v)); return true; },\n"
        "    get(_, p){ return el.getAttribute('data-' + toKebab(p)); }\n"
        "  }); }, configurable: true });\n"
        "  class DOMTokenList {\n"
        "    constructor(el, attr='class', supported=null){ this._el=el; this._attr=attr; this._supported=supported; }\n"
        "    _raw(){ const a=this._el.getAttribute(this._attr); return a===null ? '' : String(a); }\n"
        "    _write(v){ this._el.setAttribute(this._attr, String(v)); }\n"
        "    _list(){ const seen=[]; const raw=this._raw().trim().split(/\\s+/).filter(Boolean); for(const x of raw) if(!seen.includes(x)) seen.push(x); return seen; }\n"
        "    get length(){ return this._list().length; }\n"
        "    get value(){ return this._raw(); }\n"
        "    set value(v){ this._write(v); }\n"
        "    item(i){ const a = this._list(); return (i>=0&&i<a.length)?a[i]:null; }\n"
        "    contains(c){ return this._list().includes(String(c)); }\n"
        "    add(...cs){ const a = this._list(); cs.forEach(c => { if(c==='') throw new DOMException('Empty token','SyntaxError'); c=String(c); if(/\\s/.test(c)) throw new DOMException('Invalid space','InvalidCharacterError'); if(!a.includes(c)) a.push(c); }); this._write(a.join(' ')); }\n"
        "    remove(...cs){ const rs = cs.map(String); rs.forEach(c=>{ if(c==='') throw new DOMException('Empty token','SyntaxError'); if(/\\s/.test(c)) throw new DOMException('Invalid space','InvalidCharacterError'); }); this._write(this._list().filter(x => !rs.includes(x)).join(' ')); }\n"
        "    replace(o, n){ o=String(o); n=String(n); if(!o||!n) throw new DOMException('Empty','SyntaxError'); if(/\\s/.test(o)||/\\s/.test(n)) throw new DOMException('Space','InvalidCharacterError'); const a = this._list(); const idx = a.indexOf(o); if (idx < 0) return false; a[idx] = n; this._write(a.join(' ')); return true; }\n"
        "    toggle(c, f){ c=String(c); if(!c) throw new DOMException('Empty','SyntaxError'); if(/\\s/.test(c)) throw new DOMException('Space','InvalidCharacterError'); const a = this._list(); const has = a.includes(c); const want = (f !== undefined) ? !!f : !has; if (want === has) return want; if (want) a.push(c); else a.splice(a.indexOf(c), 1); this._write(a.join(' ')); return want; }\n"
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
        "  globalThis._gravityCurEv = undefined;\n"
        "  Object.defineProperty(globalThis, 'event', { get(){ return globalThis._gravityCurEv; }, set(v){ Object.defineProperty(this, 'event', { value: v, writable: true, configurable: true, enumerable: true }); }, configurable: true });\n"
        "  const _nextEvTs = () => (globalThis.performance && globalThis.performance.now) ? Number(globalThis.performance.now()) : 0;\n"
        "  class Event {\n"
        "    constructor(t, o){ if(arguments.length<1) throw new TypeError('Event requires type'); this.type=String(t); this.bubbles=!!(o&&o.bubbles); this.cancelable=!!(o&&o.cancelable); this.composed=!!(o&&o.composed); this.defaultPrevented=false; this._cancelBubble=false; this._stopped=false; this._stopped_imm=false; this._prevented=false; this.eventPhase=0; this.target=null; this.srcElement=null; this.currentTarget=null; this.isTrusted=false; this.timeStamp=_nextEvTs(); this._cp=[]; }\n"
        "    get cancelBubble(){ return !!this._stopped; }\n"
        "    set cancelBubble(v){ if(v){ this._stopped=true; this._cancelBubble=true; } }\n"
        "    get returnValue(){ return !this.defaultPrevented; }\n"
        "    set returnValue(v){ if(!v) this.preventDefault(); }\n"
        "    composedPath(){ return this.eventPhase ? (this._composedPathArr || this._cp || []) : []; }\n"
        "    stopPropagation(){ this._stopped=true; this._cancelBubble=true; }\n"
        "    stopImmediatePropagation(){ this._stopped=true; this._stopped_imm=true; this._cancelBubble=true; }\n"
        "    preventDefault(){ if(this.cancelable){ this._prevented=true; this.defaultPrevented=true; } }\n"
        "    initEvent(t, b=false, c=false){ if(this._dispatching) return; if(arguments.length<1) throw new TypeError('initEvent requires type'); this.type=String(t); this.bubbles=!!b; this.cancelable=!!c; this._stopped=false; this._stopped_imm=false; this._cancelBubble=false; this._prevented=false; this.defaultPrevented=false; }\n"
        "  }\n"
        "  Event.NONE=0; Event.CAPTURING_PHASE=1; Event.AT_TARGET=2; Event.BUBBLING_PHASE=3;\n"
        "  Object.assign(Event.prototype, { NONE:0, CAPTURING_PHASE:1, AT_TARGET:2, BUBBLING_PHASE:3 });\n"
        "  Object.defineProperty(Event.prototype, Symbol.toStringTag, { value: 'Event', configurable: true });\n"
        "  class CustomEvent extends Event { constructor(t, o){ if(arguments.length<1) throw new TypeError('CustomEvent requires type'); super(t, o); this.detail=(o&&o.detail!==undefined)?o.detail:null; } initCustomEvent(t,b=false,c=false,d=null){ if(this._dispatching) return; if(arguments.length<1) throw new TypeError('initCustomEvent requires type'); this.initEvent(t,b,c); this.detail=d; } }\n"
        "  class UIEvent extends Event { constructor(t, o){ super(t, o); this.view=(o&&o.view)||null; this.detail=(o&&o.detail)||0; } initUIEvent(t,b,c,v,d){ this.initEvent(t,b,c); this.view=v; this.detail=d; } }\n"
        "  class MouseEvent extends UIEvent { constructor(t, o){ super(t, o); this.clientX=(o&&o.clientX)||0; this.clientY=(o&&o.clientY)||0; this.button=(o&&o.button)||0; this.ctrlKey=!!(o&&o.ctrlKey); this.shiftKey=!!(o&&o.shiftKey); this.altKey=!!(o&&o.altKey); this.metaKey=!!(o&&o.metaKey); } initMouseEvent(t,b,c,v,d,sx,sy,cx,cy,ck,ak,sk,mk,btn,rt){ this.initUIEvent(t,b,c,v,d); this.clientX=cx||0; this.clientY=cy||0; this.button=btn||0; this.relatedTarget=rt||null; this.ctrlKey=!!ck; this.altKey=!!ak; this.shiftKey=!!sk; this.metaKey=!!mk; } }\n"
        "  class FocusEvent extends UIEvent { constructor(t, o){ super(t, o); this.relatedTarget=(o&&o.relatedTarget)||null; } }\n"
        "  class KeyboardEvent extends UIEvent { constructor(t, o){ super(t, o); this.key=(o&&o.key)||''; this.code=(o&&o.code)||''; this.ctrlKey=!!(o&&o.ctrlKey); this.shiftKey=!!(o&&o.shiftKey); this.altKey=!!(o&&o.altKey); this.metaKey=!!(o&&o.metaKey); } }\n"
        "  class InputEvent extends UIEvent { constructor(t, o){ super(t, o); this.data=(o&&o.data!==undefined)?o.data:null; this.inputType=(o&&o.inputType)||''; } }\n"
        "  class WheelEvent extends MouseEvent { constructor(t, o){ super(t, o); this.deltaX=(o&&o.deltaX)||0; this.deltaY=(o&&o.deltaY)||0; this.deltaZ=(o&&o.deltaZ)||0; this.deltaMode=(o&&o.deltaMode)||0; } }\n"
        "  class PointerEvent extends MouseEvent { constructor(t, o){ super(t, o); this.pointerId=(o&&o.pointerId)||0; this.pointerType=(o&&o.pointerType)||''; } }\n"
        "  class AnimationEvent extends Event { constructor(t, o){ super(t, o); this.animationName=(o&&o.animationName)||''; this.elapsedTime=(o&&o.elapsedTime)||0; this.pseudoElement=(o&&o.pseudoElement)||''; } }\n"
        "  class TransitionEvent extends Event { constructor(t, o){ super(t, o); this.propertyName=(o&&o.propertyName)||''; this.elapsedTime=(o&&o.elapsedTime)||0; this.pseudoElement=(o&&o.pseudoElement)||''; } }\n"
        "  class ProgressEvent extends Event { constructor(t, o){ super(t, o); this.lengthComputable=!!(o&&o.lengthComputable); this.loaded=(o&&o.loaded)||0; this.total=(o&&o.total)||0; } }\n"
        "  class ErrorEvent extends Event { constructor(t, o){ super(t, o); this.message=(o&&o.message)||''; this.filename=(o&&o.filename)||''; this.lineno=(o&&o.lineno)||0; this.colno=(o&&o.colno)||0; this.error=(o&&o.error)||null; } }\n"
        "  class PromiseRejectionEvent extends Event { constructor(t, o){ super(t, o); this.promise=o&&o.promise; this.reason=o&&o.reason; } }\n"
        "  class StorageEvent extends Event { constructor(t, o){ super(t, o); this.key=(o&&o.key)||null; this.oldValue=(o&&o.oldValue)||null; this.newValue=(o&&o.newValue)||null; this.url=(o&&o.url)||''; } }\n"
        "  class HashChangeEvent extends Event { constructor(t, o){ super(t, o); this.oldURL=(o&&o.oldURL)||''; this.newURL=(o&&o.newURL)||''; } }\n"
        "  class EventTarget {\n"
        "    constructor(){ this._etLs = Object.create(null); }\n"
        "    addEventListener(t, fn, o){ if(!fn) return; if(!this._etLs) this._etLs=Object.create(null); const k=String(t); if(!this._etLs[k]) this._etLs[k]=[]; const cap=!!(typeof o==='object'&&o?o.capture:o); const once=!!(typeof o==='object'&&o&&o.once); if(this._etLs[k].some(x=>x.fn===fn&&x.cap===cap)) return; this._etLs[k].push({fn,cap,once}); }\n"
        "    removeEventListener(t, fn, o){ if(!this._etLs||!this._etLs[t]) return; const cap=!!(typeof o==='object'&&o?o.capture:o); this._etLs[t]=this._etLs[t].filter(x=>x.fn!==fn||x.cap!==cap); }\n"
        "    dispatchEvent(ev){ if(!ev||ev._dispatching) throw new DOMException('Invalid state','InvalidStateError'); ev._dispatching=true; ev.target=this; ev.srcElement=this; ev.currentTarget=this; ev.eventPhase=2; ev._cp=[this]; const ls=(this._etLs&&this._etLs[ev.type])?this._etLs[ev.type].slice():[]; for(const l of ls){ if(ev._stopped_imm) break; if(l.once) this.removeEventListener(ev.type, l.fn, l.cap); try{ if(typeof l.fn==='function') l.fn.call(this, ev); else if(l.fn&&typeof l.fn.handleEvent==='function') l.fn.handleEvent(ev); }catch(e){ globalThis.reportError ? globalThis.reportError(e) : void 0; } } ev.currentTarget=null; ev.eventPhase=0; ev._dispatching=false; return !ev.defaultPrevented; }\n"
        "  }\n"
        "  globalThis.Event = Event; globalThis.CustomEvent = CustomEvent; globalThis.UIEvent = UIEvent; globalThis.MouseEvent = MouseEvent; globalThis.FocusEvent = FocusEvent; globalThis.KeyboardEvent = KeyboardEvent; globalThis.InputEvent = InputEvent; globalThis.WheelEvent = WheelEvent; globalThis.PointerEvent = PointerEvent; globalThis.AnimationEvent = AnimationEvent; globalThis.TransitionEvent = TransitionEvent; globalThis.ProgressEvent = ProgressEvent; globalThis.ErrorEvent = ErrorEvent; globalThis.PromiseRejectionEvent = PromiseRejectionEvent; globalThis.StorageEvent = StorageEvent; globalThis.HashChangeEvent = HashChangeEvent; globalThis.EventTarget = EventTarget;\n"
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
        "  globalThis._gravityReportError = function(err, msg){\n"
        "    let handled = false;\n"
        "    if (typeof globalThis.onerror === 'function') { try { handled = !!globalThis.onerror(msg, '', 0, 0, err); } catch(_){} }\n"
        "    try { const ev = new ErrorEvent('error', { message: String(msg||''), error: err, cancelable: true }); globalThis.dispatchEvent(ev); } catch(_){}\n"
        "    return handled;\n"
        "  };\n"
        "  const _nlLen = new WeakMap();\n"
        "  Object.defineProperty(NodeList.prototype, 'length', { get(){ return _nlLen.has(this) ? _nlLen.get(this) : 0; }, configurable: true });\n"
        "  HTMLCollection.prototype.item = function(i){ const n=Number(i); const idx=(Number.isFinite(n)&&n>=0)?(n>>>0):-1; return (idx>=0&&idx<this.length)?this[idx]:null; };\n"
        "  HTMLCollection.prototype.namedItem = function(n){ const a=this; n=String(n); if(!n) return null; for(let i=0;i<a.length;i++){ const e=a[i]; if(e&&e.getAttribute&&(e.getAttribute('id')===n||(e.namespaceURI==='http://www.w3.org/1999/xhtml'&&e.getAttribute('name')===n))) return e; } return null; };\n"
        "  HTMLCollection.prototype[Symbol.iterator] = function*(){ for(let i=0;i<this.length;i++) yield this[i]; };\n"
        "  NodeList.prototype.item = function(i){ const n=Number(i); const idx=(Number.isFinite(n)&&n>=0)?(n>>>0):-1; return (idx>=0&&idx<this.length)?this[idx]:null; };\n"
        "  NodeList.prototype.values = function*(){ for(let i=0;i<this.length;i++) yield this[i]; };\n"
        "  NodeList.prototype.keys = function*(){ for(let i=0;i<this.length;i++) yield i; };\n"
        "  NodeList.prototype.entries = function*(){ for(let i=0;i<this.length;i++) yield [i, this[i]]; };\n"
        "  NodeList.prototype.forEach = function(fn, ta){ for(let i=0;i<this.length;i++) fn.call(ta, this[i], i, this); };\n"
        "  NodeList.prototype[Symbol.iterator] = NodeList.prototype.values;\n"
        "  const wrapColl = arr => { if (!arr) return arr; const o = Object.create(NodeList.prototype); _nlLen.set(o, arr.length); for (let i = 0; i < arr.length; i++) o[i] = arr[i]; return o; };\n"
        "  const isHtmlNS = e => e && e.namespaceURI === 'http://www.w3.org/1999/xhtml';\n"
        "  const collNamed = (a, n) => { if(!n) return undefined; for(const e of a) if(e&&e.getAttribute&&(e.getAttribute('id')===n||(isHtmlNS(e)&&e.getAttribute('name')===n))) return e; return undefined; };\n"
        "  const collNames = a => { const ns=[]; for(const e of a){ if(!e||!e.getAttribute) continue; const id=e.getAttribute('id'); if(id&&!ns.includes(id)) ns.push(id); if(isHtmlNS(e)){ const nm=e.getAttribute('name'); if(nm&&!ns.includes(nm)) ns.push(nm); } } return ns; };\n"
        "  const makeLiveColl = (fetcher, isNodeList=false) => {\n"
        "    const target = Object.create(isNodeList ? NodeList.prototype : HTMLCollection.prototype);\n"
        "    const isIdxP = p => typeof p === 'string' && /^(0|[1-9]\\d*)$/.test(p) && Number(p) < 4294967295;\n"
        "    const pxy = new Proxy(target, {\n"
        "      get(t, p, r){\n"
        "        if ((p === 'length' || p === 'item' || (!isNodeList && p === 'namedItem')) && r !== pxy) throw new TypeError('Illegal invocation');\n"
        "        if (p === 'length') return fetcher().length;\n"
        "        if (p === 'item') return i => { const a=fetcher(); const n=Number(i); const idx=(Number.isFinite(n)&&n>=0)?(n>>>0):-1; return (idx>=0&&idx<a.length)?a[idx]:null; };\n"
        "        if (!isNodeList && p === 'namedItem') return k => collNamed(fetcher(), String(k)) || null;\n"
        "        if (isIdxP(p)) { const a=fetcher(); const idx=Number(p); return idx<a.length?a[idx]:undefined; }\n"
        "        if (typeof p === 'string' && Object.prototype.hasOwnProperty.call(t, p)) return Reflect.get(t, p, r);\n"
        "        if (!isNodeList && typeof p === 'string') { const el = collNamed(fetcher(), p); if (el !== undefined) return el; }\n"
        "        if (p in t) return Reflect.get(t, p, r);\n"
        "        return undefined;\n"
        "      },\n"
        "      set(t, p, v, r){ if(r !== pxy) { Object.defineProperty(r, p, { value: v, writable: true, enumerable: true, configurable: true }); return true; } if(isIdxP(p) || (!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(fetcher(), p)!==undefined)) return false; return Reflect.set(t, p, v, t); },\n"
        "      deleteProperty(t, p){ if(isIdxP(p) && Number(p)<fetcher().length) return false; if(!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(fetcher(), p)!==undefined) return false; return Reflect.deleteProperty(t, p); },\n"
        "      defineProperty(t, p, d){ if(isIdxP(p) || (!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(fetcher(), p)!==undefined)) return false; return Reflect.defineProperty(t, p, d); },\n"
        "      has(t, p){ if(p==='length'||p==='item'||(!isNodeList&&p==='namedItem')) return true; const a=fetcher(); if(isIdxP(p)) return Number(p)<a.length; if(!isNodeList && typeof p==='string'&&collNamed(a, p)!==undefined) return true; return p in t; },\n"
        "      ownKeys(t){ const a=fetcher(); const ks=[]; for(let i=0;i<a.length;i++) ks.push(String(i)); if(!isNodeList){ for(const nm of collNames(a)) if(!ks.includes(nm)) ks.push(nm); } for(const k of Reflect.ownKeys(t)) if(!ks.includes(k)) ks.push(k); return ks; },\n"
        "      getOwnPropertyDescriptor(t, p){ const a=fetcher(); if(isIdxP(p)&&Number(p)<a.length) return {enumerable:true,configurable:true,writable:false,value:a[Number(p)]}; if(!isNodeList&&typeof p==='string'&&Object.prototype.hasOwnProperty.call(t, p)) return Reflect.getOwnPropertyDescriptor(t,p); if(!isNodeList&&typeof p==='string'){ const el=collNamed(a,p); if(el!==undefined) return {enumerable:false,configurable:true,writable:false,value:el}; } return Reflect.getOwnPropertyDescriptor(t,p); }\n"
        "    });\n"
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
        "  ep.querySelectorAll = function(s){ return wrapColl(origQSA.call(this, s)); };\n"
        "  ep.getElementsByTagName = function(t){ const s=this, q=String(t); return makeLiveColl(()=>origGTN.call(s, q)); };\n"
        "  ep.getElementsByTagNameNS = function(ns, t){ const s=this, q=String(t); return makeLiveColl(()=>origGTNS.call(s, ns, q)); };\n"
        "  ep.getElementsByClassName = function(c){ const s=this; const cls=String(c).trim().split(/\\s+/).filter(Boolean); if(!cls.length) return wrapColl([]); return makeLiveColl(()=>origQSA.call(s, '.'+cls.join('.'))); };\n"
        "  ep.closest = function(s){ let cur=this; while(cur && cur.nodeType===1){ if(cur.matches&&cur.matches(s)) return cur; cur=cur.parentElement; } return null; };\n"
        "  ep.webkitMatchesSelector = ep.matches;\n"
        "  ep.scrollIntoView = function(){};\n"
        "  Object.defineProperty(ep, 'isConnected', { get(){ const r = this.getRootNode({composed: true}); return !!r && r.nodeType === 9; }, configurable: true });\n"
        "  const docProtoMixin = obj => {\n"
        "    const dQA = obj.querySelectorAll; const dTN = obj.getElementsByTagName; const dTNS = obj.getElementsByTagNameNS;\n"
        "    if (dQA) obj.querySelectorAll = function(s){ return wrapColl(dQA.call(this, s)); };\n"
        "    if (dTN) obj.getElementsByTagName = function(t){ const s=this, q=String(t); return makeLiveColl(()=>dTN.call(s, q)); };\n"
        "    if (dTNS) obj.getElementsByTagNameNS = function(ns, t){ const s=this, q=String(t); return makeLiveColl(()=>dTNS.call(s, ns, q)); };\n"
        "    obj.getElementsByClassName = function(c){ const s=this; const cls=String(c).trim().split(/\\s+/).filter(Boolean); if(!cls.length) return wrapColl([]); return makeLiveColl(()=>s.querySelectorAll('.'+cls.join('.'))); };\n"
        "    obj.getElementsByName = function(nm){ const s=this; const q=String(nm); return makeLiveColl(()=>Array.from(s.querySelectorAll('[name]')).filter(e=>e.getAttribute('name')===q), true); };\n"
        "  };\n"
        "  docProtoMixin(document); docProtoMixin(ddProto);\n"
        "})(_gravityElProto, _gravityDetachedDocProto, _gravitySetStyle, _gravityTextEncode, _gravityTextDecode);";
    JSValue br = JS_Eval(ctx, kBootJs.data(), kBootJs.size(), "<gravity-boot>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br)) record_js_exception(vm);
    JS_FreeValue(ctx, br);

    static constexpr std::string_view kBootDomExtrasJs =
        "(function(ep, ddProto){\n"
        "  class Attr extends globalThis.Node {\n"
        "    constructor(n, v=''){ super(); this._isAttr=true; this.name=String(n); this.localName=this.name; this._v=String(v); this.namespaceURI=null; this.prefix=null; this.ownerElement=null; this.specified=true; Object.defineProperty(this, 'ownerDocument', { value: globalThis.document, writable: true, configurable: true }); }\n"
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
        "  const oGAN = ep.getAttributeNode, oGANNS = ep.getAttributeNodeNS, oSAN = ep.setAttributeNode, oSANNS = ep.setAttributeNodeNS, oRAN = ep.removeAttributeNode;\n"
        "  ep.getAttributeNode = function(k){ return wrapAttr(this, oGAN.call(this, k)); };\n"
        "  ep.getAttributeNodeNS = function(ns, k){ return wrapAttr(this, oGANNS.call(this, ns, k)); };\n"
        "  ep.setAttributeNode = function(a){ if(a && a.ownerElement && a.ownerElement !== this) throw new DOMException('InUseAttributeError','InUseAttributeError'); const prev = oSAN.call(this, a); if(a) getAttrMap(this).set(attrKey(a), a); if(prev){ getAttrMap(this).delete(attrKey(prev)); prev.ownerElement = null; } return prev ? wrapAttr(this, prev) : null; };\n"
        "  ep.setAttributeNodeNS = ep.setAttributeNode;\n"
        "  ep.removeAttributeNode = function(a){ const r = oRAN.call(this, a); if(a){ getAttrMap(this).delete(attrKey(a)); a.ownerElement = null; } return a; };\n"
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
        "            if (typeof p === 'string') return el.getAttributeNode(p) || undefined;\n"
        "            return undefined;\n"
        "          },\n"
        "          has(t, p){ const a=list(); if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)) return Number(p)<a.length; if(typeof p==='string'&&el.getAttributeNode(p)) return true; return p in t; },\n"
        "          ownKeys(t){ const a=list(); const ks=[]; for(let i=0;i<a.length;i++) ks.push(String(i)); for(const attr of a) if(attr.name && !ks.includes(attr.name)) ks.push(attr.name); return ks; },\n"
        "          getOwnPropertyDescriptor(t, p){ const a=list(); if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)&&Number(p)<a.length) return {enumerable:true,configurable:true,value:a[Number(p)]}; return Reflect.getOwnPropertyDescriptor(t,p); }\n"
        "        });\n"
        "        nnmElMap.set(cached, el);\n"
        "        nnmCache.set(el, cached);\n"
        "        return cached;\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  const liveRanges = new Set();\n"
        "  globalThis._gravityLiveRanges = liveRanges;\n"
        "  const nodeLen = n => (n.nodeType===3||n.nodeType===4||n.nodeType===7||n.nodeType===8)?(n.data||'').length:(n.nodeType===2?0:(n.childNodes||[]).length);\n"
        "  const treePath = n => { const p=[]; let c=n; while(c){ p.unshift(c); c=c.parentNode; } return p; };\n"
        "  const childIdx = (p, c) => { const cs=p.childNodes||[]; for(let i=0;i<cs.length;i++) if(cs[i]===c) return i; return -1; };\n"
        "  const cmpBP = (c1, o1, c2, o2) => {\n"
        "    if (c1 === c2) return o1 < o2 ? -1 : (o1 > o2 ? 1 : 0);\n"
        "    const p1 = treePath(c1), p2 = treePath(c2);\n"
        "    if (p1[0] !== p2[0]) return 0;\n"
        "    let i=0; while(i<p1.length && i<p2.length && p1[i]===p2[i]) i++;\n"
        "    if (i===p1.length) { const idx = childIdx(c1, p2[i]); return o1 <= idx ? -1 : 1; }\n"
        "    if (i===p2.length) { const idx = childIdx(c2, p1[i]); return idx < o2 ? -1 : 1; }\n"
        "    return childIdx(p1[i-1], p1[i]) < childIdx(p1[i-1], p2[i]) ? -1 : 1;\n"
        "  };\n"
        "  const toUint16 = v => { const n = Number(v); if (!Number.isFinite(n) || n === 0) return 0; const m = Math.trunc(n) % 65536; return m < 0 ? m + 65536 : m; };\n"
        "  class Range {\n"
        "    constructor(doc){ const d=doc||document; this.startContainer=d; this.startOffset=0; this.endContainer=d; this.endOffset=0; liveRanges.add(typeof WeakRef==='function' ? new WeakRef(this) : { deref:()=>this }); }\n"
        "    get collapsed(){ return this.startContainer===this.endContainer && this.startOffset===this.endOffset; }\n"
        "    get commonAncestorContainer(){ const p1=treePath(this.startContainer), p2=treePath(this.endContainer); let i=0; while(i<p1.length&&i<p2.length&&p1[i]===p2[i]) i++; return i>0?p1[i-1]:this.startContainer; }\n"
        "    _checkNodeOffset(n, o){ if(!n||n.nodeType===10) throw new DOMException('Invalid container','InvalidNodeTypeError'); if(o<0||o>nodeLen(n)) throw new DOMException('Offset out of range','IndexSizeError'); }\n"
        "    setStart(n, o){ o = toUint16(o); this._checkNodeOffset(n, o); this.startContainer=n; this.startOffset=o; if(cmpBP(this.startContainer,this.startOffset,this.endContainer,this.endOffset)>0 || treePath(this.startContainer)[0]!==treePath(this.endContainer)[0]){ this.endContainer=n; this.endOffset=o; } }\n"
        "    setEnd(n, o){ o = toUint16(o); this._checkNodeOffset(n, o); this.endContainer=n; this.endOffset=o; if(cmpBP(this.startContainer,this.startOffset,this.endContainer,this.endOffset)>0 || treePath(this.startContainer)[0]!==treePath(this.endContainer)[0]){ this.startContainer=n; this.startOffset=o; } }\n"
        "    _idx(n){ if(!n||!n.parentNode) return -1; return childIdx(n.parentNode, n); }\n"
        "    setStartBefore(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setStart(n.parentNode, this._idx(n)); }\n"
        "    setStartAfter(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setStart(n.parentNode, this._idx(n)+1); }\n"
        "    setEndBefore(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setEnd(n.parentNode, this._idx(n)); }\n"
        "    setEndAfter(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setEnd(n.parentNode, this._idx(n)+1); }\n"
        "    collapse(toStart=false){ if(toStart){ this.endContainer=this.startContainer; this.endOffset=this.startOffset; } else { this.startContainer=this.endContainer; this.startOffset=this.endOffset; } }\n"
        "    selectNode(n){ if(!n||!n.parentNode) throw new DOMException('No parent','InvalidNodeTypeError'); this.setStartBefore(n); this.setEndAfter(n); }\n"
        "    selectNodeContents(n){ if(!n||n.nodeType===10) throw new DOMException('Doctype','InvalidNodeTypeError'); this.startContainer=n; this.startOffset=0; this.endContainer=n; this.endOffset=nodeLen(n); }\n"
        "    compareBoundaryPoints(how, sr){ if(arguments.length<2||!sr||typeof sr!=='object'||!('startContainer' in sr)) throw new TypeError(); how = toUint16(how); if(how>3) throw new DOMException('NotSupported','NotSupportedError'); if(treePath(this.startContainer)[0]!==treePath(sr.startContainer)[0]) throw new DOMException('Wrong doc','WrongDocumentError'); if(how===0) return cmpBP(this.startContainer,this.startOffset,sr.startContainer,sr.startOffset); if(how===1) return cmpBP(this.startContainer,this.startOffset,sr.endContainer,sr.endOffset); if(how===2) return cmpBP(this.endContainer,this.endOffset,sr.endContainer,sr.endOffset); return cmpBP(this.endContainer,this.endOffset,sr.startContainer,sr.startOffset); }\n"
        "    comparePoint(n, o){ o=toUint16(o); if(!n||typeof n!=='object'||!n.nodeType) throw new TypeError(); if(treePath(n)[0]!==treePath(this.startContainer)[0]) throw new DOMException('WrongDoc','WrongDocumentError'); this._checkNodeOffset(n,o); if(cmpBP(n,o,this.startContainer,this.startOffset)<0) return -1; if(cmpBP(n,o,this.endContainer,this.endOffset)>0) return 1; return 0; }\n"
        "    isPointInRange(n, o){ if(!n||typeof n!=='object'||!n.nodeType) throw new TypeError(); if(treePath(n)[0]!==treePath(this.startContainer)[0]) return false; return this.comparePoint(n,o)===0; }\n"
        "    intersectsNode(n){ if(!n||typeof n!=='object'||!n.nodeType) throw new TypeError(); if(treePath(n)[0]!==treePath(this.startContainer)[0]) return false; const p=n.parentNode; if(!p) return true; const idx=childIdx(p,n); return cmpBP(p,idx,this.endContainer,this.endOffset)<0 && cmpBP(p,idx+1,this.startContainer,this.startOffset)>0; }\n"
        "    cloneRange(){ const r=new Range(this._od()); r.startContainer=this.startContainer; r.startOffset=this.startOffset; r.endContainer=this.endContainer; r.endOffset=this.endOffset; return r; }\n"
        "    _od(){ return this.startContainer.nodeType===9 ? this.startContainer : (this.startContainer.ownerDocument||document); }\n"
        "    cloneContents(){ const df=this._od().createDocumentFragment(); if(this.collapsed) return df; if(this.startContainer===this.endContainer){ const sc=this.startContainer; if(sc.nodeType===3||sc.nodeType===4||sc.nodeType===8){ const c=sc.cloneNode(false); c.data=(sc.data||'').slice(this.startOffset,this.endOffset); df.appendChild(c); } else { const cs=sc.childNodes||[]; for(let i=this.startOffset;i<this.endOffset&&i<cs.length;i++) df.appendChild(cs[i].cloneNode(true)); } } return df; }\n"
        "    deleteContents(){ if(this.collapsed) return; if(this.startContainer===this.endContainer){ const sc=this.startContainer; if(sc.nodeType===3||sc.nodeType===4||sc.nodeType===8){ sc.deleteData(this.startOffset, this.endOffset-this.startOffset); } else { const cs=(sc.childNodes||[]).slice(this.startOffset, this.endOffset); cs.forEach(c=>sc.removeChild(c)); } this.endOffset=this.startOffset; } }\n"
        "    extractContents(){ const df=this.cloneContents(); this.deleteContents(); return df; }\n"
        "    insertNode(n){ if(!n) return; if(this.startContainer.nodeType===2) throw new DOMException('HierarchyRequestError','HierarchyRequestError'); if(this.startContainer.nodeType===3){ const right=this.startContainer.splitText(this.startOffset); this.startContainer.parentNode.insertBefore(n, right); } else { const ref=(this.startContainer.childNodes||[])[this.startOffset]||null; this.startContainer.insertBefore(n, ref); } }\n"
        "    surroundContents(np){ if(!np) return; const df=this.extractContents(); if(np.nodeType===1) while(np.firstChild) np.removeChild(np.firstChild); this.insertNode(np); np.appendChild(df); this.selectNode(np); }\n"
        "    detach(){ this._detached = true; }\n"
        "    toString(){ const sc=this.startContainer, ec=this.endContainer; if(sc.nodeType===2||sc.nodeType===10||ec.nodeType===2) return ''; if((sc.nodeType===3||sc.nodeType===4)&&sc===ec) return (sc.data||'').slice(this.startOffset,this.endOffset); return this.commonAncestorContainer.textContent||''; }\n"
        "  }\n"
        "  Range.START_TO_START=0; Range.START_TO_END=1; Range.END_TO_END=2; Range.END_TO_START=3;\n"
        "  Object.assign(Range.prototype, { START_TO_START:0, START_TO_END:1, END_TO_END:2, END_TO_START:3 });\n"
        "  globalThis.Range = Range;\n"
        "  const eachRange = fn => { if (liveRanges.size === 0) return; for (const wr of liveRanges) { const r = wr.deref(); if (!r || r._detached) { liveRanges.delete(wr); continue; } fn(r); } };\n"
        "  const isIncDesc = (n, root) => { let c=n; while(c){ if(c===root) return true; c=c.parentNode; } return false; };\n"
        "  const onReplaceData = (node, off, delLen, insLen) => {\n"
        "    eachRange(r => {\n"
        "      if (r.startContainer === node) { if (r.startOffset > off && r.startOffset <= off + delLen) r.startOffset = off; else if (r.startOffset > off + delLen) r.startOffset += insLen - delLen; }\n"
        "      if (r.endContainer === node) { if (r.endOffset > off && r.endOffset <= off + delLen) r.endOffset = off; else if (r.endOffset > off + delLen) r.endOffset += insLen - delLen; }\n"
        "    });\n"
        "  };\n"
        "  const onPreRemove = (parent, child, oldIdx) => {\n"
        "    eachRange(r => {\n"
        "      if (isIncDesc(r.startContainer, child)) { r.startContainer = parent; r.startOffset = oldIdx; }\n"
        "      if (isIncDesc(r.endContainer, child)) { r.endContainer = parent; r.endOffset = oldIdx; }\n"
        "      if (r.startContainer === parent && r.startOffset > oldIdx) r.startOffset--;\n"
        "      if (r.endContainer === parent && r.endOffset > oldIdx) r.endOffset--;\n"
        "    });\n"
        "  };\n"
        "  const onPreInsert = (parent, node, insIdx) => {\n"
        "    const count = (node && node.nodeType === 11) ? (node.childNodes||[]).length : 1;\n"
        "    if (node && node.nodeType === 11) { const chs=Array.from(node.childNodes||[]); for (let k=chs.length-1;k>=0;k--) onPreRemove(node, chs[k], k); }\n"
        "    else if (node && node.parentNode) { const oldP=node.parentNode; const oldI=childIdx(oldP, node); if (oldI >= 0) { if (oldP === parent && oldI < insIdx) insIdx--; onPreRemove(oldP, node, oldI); } }\n"
        "    eachRange(r => {\n"
        "      if (r.startContainer === parent && r.startOffset > insIdx) r.startOffset += count;\n"
        "      if (r.endContainer === parent && r.endOffset > insIdx) r.endOffset += count;\n"
        "    });\n"
        "  };\n"
        "  const origAppD = ep.appendData, origInsD = ep.insertData, origDelD = ep.deleteData, origRepD = ep.replaceData, origSplit = ep.splitText;\n"
        "  ep.appendData = function(d){ if(arguments.length<1) return origAppD.call(this); const s=String(d); const off=(this.data||'').length; onReplaceData(this, off, 0, s.length); return origAppD.call(this, s); };\n"
        "  ep.insertData = function(o, d){ if(arguments.length<2) return origInsD.apply(this, arguments); const s=String(d); const off=o>>>0; onReplaceData(this, off, 0, s.length); return origInsD.call(this, off, s); };\n"
        "  ep.deleteData = function(o, c){ if(arguments.length<2) return origDelD.apply(this, arguments); const off=o>>>0, cnt=c>>>0; const maxC=Math.max(0,(this.data||'').length-off); const del=Math.min(cnt,maxC); onReplaceData(this, off, del, 0); return origDelD.call(this, off, cnt); };\n"
        "  ep.replaceData = function(o, c, d){ if(arguments.length<3) return origRepD.apply(this, arguments); const s=String(d); const off=o>>>0, cnt=c>>>0; const maxC=Math.max(0,(this.data||'').length-off); const del=Math.min(cnt,maxC); onReplaceData(this, off, del, s.length); return origRepD.call(this, off, cnt, s); };\n"
        "  ep.splitText = function(o){\n"
        "    if(arguments.length<1) return origSplit.call(this);\n"
        "    const off=o>>>0; const p=this.parentNode; const idx=p?childIdx(p,this):-1;\n"
        "    const newNode = origSplit.call(this, off);\n"
        "    eachRange(r => {\n"
        "      if (r.startContainer === this && r.startOffset > off) { r.startContainer = newNode; r.startOffset -= off; }\n"
        "      if (r.endContainer === this && r.endOffset > off) { r.endContainer = newNode; r.endOffset -= off; }\n"
        "      if (p && idx >= 0 && r.startContainer === p && r.startOffset > idx) r.startOffset++;\n"
        "      if (p && idx >= 0 && r.endContainer === p && r.endOffset > idx) r.endOffset++;\n"
        "    });\n"
        "    return newNode;\n"
        "  };\n"
        "  const hookMut = (obj) => {\n"
        "    const oAC = obj.appendChild, oRC = obj.removeChild, oIB = obj.insertBefore, oRpC = obj.replaceChild;\n"
        "    obj.appendChild = function(n){ const idx=(this.childNodes||[]).length; onPreInsert(this, n, idx); return oAC.call(this, n); };\n"
        "    obj.insertBefore = function(n, ref){ const idx = ref ? childIdx(this, ref) : (this.childNodes||[]).length; if(idx>=0) onPreInsert(this, n, idx); return oIB.call(this, n, ref); };\n"
        "    obj.removeChild = function(n){ const idx=childIdx(this, n); if(idx>=0) onPreRemove(this, n, idx); return oRC.call(this, n); };\n"
        "    obj.replaceChild = function(n, oldC){ const idx=childIdx(this, oldC); if(idx>=0){ onPreRemove(this, oldC, idx); onPreInsert(this, n, idx); } return oRpC.call(this, n, oldC); };\n"
        "  };\n"
        "  hookMut(ep); hookMut(ddProto); hookMut(document);\n"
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
        "  ep.append = function(...a){ ensureNoCycle(this, a); const f=toNodes(this, a); while(f.firstChild) this.appendChild(f.firstChild); };\n"
        "  ep.prepend = function(...a){ ensureNoCycle(this, a); const f=toNodes(this, a); const first=this.firstChild; while(f.firstChild) this.insertBefore(f.firstChild, first); };\n"
        "  ep.replaceChildren = function(...a){ ensureNoCycle(this, a); const d=(this.nodeType===9)?this:(this.ownerDocument||document); const oldCh=Array.from(this.childNodes||[]); const args=a.map(x=>(typeof x==='object'&&x!==null&&x.nodeType)?x:d.createTextNode(String(x))); for(const x of args){ if(x.nodeType!==11&&x.parentNode){ const op=x.parentNode; const oi=childIdx(op,x); if(oi>=0) onPreRemove(op,x,oi); } } for(let k=oldCh.length-1;k>=0;k--) onPreRemove(this,oldCh[k],k); globalThis._gravityNativeReplaceChildren(this, args); };\n"
        "  ep.moveBefore = function(node, child){ if(!node||typeof node!=='object'||!node.nodeType) throw new TypeError('moveBefore requires Node'); const d1=(this.nodeType===9)?this:(this.ownerDocument||document); const d2=(node.nodeType===9)?node:(node.ownerDocument||document); if(d1!==d2||node.nodeType===9||node.nodeType===11||(node.contains&&node.contains(this))) throw new DOMException('HierarchyRequestError','HierarchyRequestError'); if(!node.parentNode) throw new DOMException('HierarchyRequestError','HierarchyRequestError'); if(node.localName==='option'&&this.localName!=='select'&&this.localName!=='optgroup') node._wasSelected=!!node.selected; const oldP=node.parentNode; const oldI=childIdx(oldP,node); if(globalThis._gravityOnNodeMove) globalThis._gravityOnNodeMove(node); let refIdx = child ? childIdx(this, child) : (this.childNodes||[]).length; if(oldP===this&&oldI>=0&&oldI<refIdx) refIdx--; onPreRemove(oldP,node,oldI); globalThis._gravityNativeMoveBefore(this, node, child===undefined?null:child); if(globalThis._gravitySyncIds) globalThis._gravitySyncIds(); };\n"
        "  ep.before = function(...a){ const p=this.parentNode; if(!p) return; ensureNoCycle(p, a); const s=new Set(a.filter(x=>x&&typeof x==='object')); const vp=viablePrev(this, a); let ref=vp?vp.nextSibling:p.firstChild; while(ref&&s.has(ref)) ref=ref.nextSibling; const f=toNodes(this, a); while(f.firstChild) p.insertBefore(f.firstChild, ref); };\n"
        "  ep.after = function(...a){ const p=this.parentNode; if(!p) return; ensureNoCycle(p, a); const vn=viableNext(this, a); const f=toNodes(this, a); while(f.firstChild) p.insertBefore(f.firstChild, vn); };\n"
        "  ep.replaceWith = function(...a){ const p=this.parentNode; if(!p) return; ensureNoCycle(p, a); const vn=viableNext(this, a); const f=toNodes(this, a); if(this.parentNode===p) p.removeChild(this); while(f.firstChild) p.insertBefore(f.firstChild, vn); };\n"
        "  ddProto.append = ep.append; ddProto.prepend = ep.prepend; ddProto.replaceChildren = ep.replaceChildren; ddProto.moveBefore = ep.moveBefore;\n"
        "  document.append = ep.append; document.prepend = ep.prepend; document.replaceChildren = ep.replaceChildren; document.moveBefore = ep.moveBefore;\n"
        "  class CSSStyleSheet {\n"
        "    constructor(text=''){ this._rules=[]; this.disabled=false; if(text) this.replaceSync(text); }\n"
        "    get cssRules(){ return this._rules; }\n"
        "    get rules(){ return this._rules; }\n"
        "    _parseOne(rawRule, strictThrow){\n"
        "      const str = String(rawRule || '').trim();\n"
        "      const lb = str.indexOf('{'); const rb = str.lastIndexOf('}');\n"
        "      if (lb < 0 || rb <= lb || str.slice(rb + 1).trim() !== '') { if (strictThrow) throw new DOMException('Invalid rule', 'SyntaxError'); return null; }\n"
        "      const lhs = str.slice(0, lb).trim(); const rhs = str.slice(lb + 1, rb).trim();\n"
        "      if (lhs.startsWith('@')) return { type: 0, cssText: str, selectorText: lhs, style: {} };\n"
        "      const canonSel = globalThis._gravityCanonicalizeSelector(lhs);\n"
        "      if (canonSel === null) { if (strictThrow) throw new DOMException('Invalid selector', 'SyntaxError'); return null; }\n"
        "      return { type: 1, selectorText: canonSel, cssText: rhs ? (canonSel + ' { ' + rhs + ' }') : (canonSel + ' { }'), style: {} };\n"
        "    }\n"
        "    _parseCssText(txt){ const out=[]; let s=String(txt||''); let i=0; while(i<s.length){ const lb=s.indexOf('{',i); if(lb<0) break; let d=1, j=lb+1; while(j<s.length&&d>0){ if(s[j]==='{') d++; else if(s[j]==='}') d--; j++; } if(d!==0) break; const r=this._parseOne(s.slice(i,j), false); if(r) out.push(r); i=j; } return out; }\n"
        "    replaceSync(txt){ this._rules = this._parseCssText(txt); return this; }\n"
        "    replace(txt){ return Promise.resolve(this.replaceSync(txt)); }\n"
        "    insertRule(rule, idx){ const i=(idx===undefined)?0:(idx|0); if(i<0||i>this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); const parsed=this._parseOne(rule, true); this._rules.splice(i, 0, parsed); return i; }\n"
        "    deleteRule(idx){ const i=idx|0; if(i<0||i>=this._rules.length) throw new DOMException('IndexSizeError','IndexSizeError'); this._rules.splice(i, 1); }\n"
        "  }\n"
        "  globalThis.CSSStyleSheet = CSSStyleSheet;\n"
        "  Object.defineProperty(ep, 'sheet', { get(){ if(this.tagName==='STYLE' || this.tagName==='style'){ if(!this._cachedSheet) this._cachedSheet = new CSSStyleSheet(this.textContent||''); return this._cachedSheet; } return null; }, configurable: true });\n"
        "  class DOMImplementation {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    createHTMLDocument(title){ const d = new globalThis.DOMParser().parseFromString('<!DOCTYPE html><html><head></head><body></body></html>', 'text/html'); if(title!==undefined){ const te=d.createElement('title'); te.appendChild(d.createTextNode(String(title))); if(d.head) d.head.appendChild(te); } return d; }\n"
        "    createDocument(ns, qn, dt){ if(arguments.length<2) throw new TypeError('createDocument requires at least 2 arguments'); if(arguments.length>=3&&dt!==null&&dt!==undefined&&!(dt&&typeof dt==='object'&&dt.nodeType===10)) throw new TypeError('doctype must be DocumentType'); const nsVal=(ns===null||ns===undefined||ns==='')?null:String(ns); const qnStr=(qn===null)?'':String(qn); const d = globalThis._gravityNewDocument(true, nsVal==='http://www.w3.org/1999/xhtml'?'application/xhtml+xml':(nsVal==='http://www.w3.org/2000/svg'?'image/svg+xml':'application/xml')); Object.setPrototypeOf(d, globalThis.XMLDocument.prototype); const rootEl = (qnStr!=='') ? d.createElementNS(nsVal, qnStr) : null; if(dt) d.appendChild(dt); if(rootEl) d.appendChild(rootEl); return d; }\n"
        "    createDocumentType(q,p,s){ if(arguments.length<3) throw new TypeError(); const qn=String(q); if(/[\\t\\n\\f\\r >]/.test(qn)) throw new DOMException('Invalid doctype name','InvalidCharacterError'); return this._doc && this._doc._createDoctype ? this._doc._createDoctype(qn,String(p),String(s)) : document._createDoctype(qn,String(p),String(s)); }\n"
        "    hasFeature(){ return true; }\n"
        "  }\n"
        "  globalThis.DOMImplementation = DOMImplementation;\n"
        "  const relCache = new WeakMap();\n"
        "  const hasRelList = el => { const ln=el.localName, ns=el.namespaceURI; return (ns==='http://www.w3.org/1999/xhtml'&&(ln==='a'||ln==='area'||ln==='link'))||(ln==='a'&&(ns==='http://www.w3.org/2000/svg'||ns==='http://www.w3.org/1998/Math/MathML')); };\n"
        "  Object.defineProperty(ep, 'relList', { get(){ if(!hasRelList(this)) return undefined; let c=relCache.get(this); if(!c){ c=globalThis._gravityMakeDtl(this,'rel',['noopener','noreferrer','opener']); relCache.set(this,c); } return c; }, set(v){ if(hasRelList(this)) this.relList.value=String(v); }, configurable: true });\n"
        "  const dtlProp = (tag, attr) => { const wm = new WeakMap(); return { get(){ if(this.namespaceURI!=='http://www.w3.org/1999/xhtml'||this.localName!==tag) return undefined; let c=wm.get(this); if(!c){ c=globalThis._gravityMakeDtl(this,attr,null); wm.set(this,c); } return c; }, set(v){ if(this[attr]) this[attr].value=String(v); }, configurable: true }; };\n"
        "  if (globalThis.HTMLOutputElement) Object.defineProperty(globalThis.HTMLOutputElement.prototype, 'htmlFor', dtlProp('output', 'for'));\n"
        "  if (globalThis.HTMLIFrameElement) Object.defineProperty(globalThis.HTMLIFrameElement.prototype, 'sandbox', dtlProp('iframe', 'sandbox'));\n"
        "  if (globalThis.HTMLLinkElement) Object.defineProperty(globalThis.HTMLLinkElement.prototype, 'sizes', dtlProp('link', 'sizes'));\n"
        "  const ehAlias = { webkitanimationstart:'webkitAnimationStart', webkitanimationend:'webkitAnimationEnd', webkitanimationiteration:'webkitAnimationIteration', webkittransitionend:'webkitTransitionEnd' };\n"
        "  const defEH = (obj, evName, targetWin=false) => {\n"
        "    const prop = 'on' + evName;\n"
        "    const alias = ehAlias[evName] || null;\n"
        "    const store = new WeakMap();\n"
        "    Object.defineProperty(obj, prop, {\n"
        "      get(){ const tgt = targetWin ? globalThis : this; const e = store.get(tgt); return e ? e.fn : null; },\n"
        "      set(fn){ const tgt = targetWin ? globalThis : this; const prev = store.get(tgt); if(prev){ tgt.removeEventListener(evName, prev.wrap); if(alias) tgt.removeEventListener(alias, prev.wrap); } const v = (typeof fn === 'function') ? fn : null; if(v){ const wrap = ev => v.call(tgt, ev); store.set(tgt, {fn:v, wrap}); tgt.addEventListener(evName, wrap); if(alias) tgt.addEventListener(alias, wrap); } else { store.delete(tgt); } },\n"
        "      configurable: true\n"
        "    });\n"
        "  };\n"
        "  for (const wn of ['blur','error','focus','load','resize','scroll','afterprint','beforeprint','beforeunload','hashchange','languagechange','message','messageerror','offline','online','pagehide','pageshow','popstate','rejectionhandled','storage','unhandledrejection','unload']) {\n"
        "    if (!(('on'+wn) in globalThis)) defEH(globalThis, wn, true);\n"
        "    if (globalThis.HTMLBodyElement) defEH(globalThis.HTMLBodyElement.prototype, wn, true);\n"
        "    if (globalThis.HTMLFrameSetElement) defEH(globalThis.HTMLFrameSetElement.prototype, wn, true);\n"
        "  }\n"
        "  for (const en of ['click','dblclick','mousedown','mouseup','mousemove','mouseover','mouseout','keydown','keyup','keypress','input','change','submit','animationstart','animationend','animationiteration','transitionend','webkitanimationstart','webkitanimationend','webkitanimationiteration','webkittransitionend']) {\n"
        "    if (!(('on'+en) in globalThis)) defEH(globalThis, en, false);\n"
        "    if (globalThis.HTMLElement) defEH(globalThis.HTMLElement.prototype, en, false);\n"
        "    if (globalThis.SVGElement && en.startsWith('webkit')) defEH(globalThis.SVGElement.prototype, en, false);\n"
        "    if (en.startsWith('webkit')) defEH(globalThis.Document.prototype, en, false);\n"
        "  }\n"
        "  globalThis.frames = globalThis;\n"
        "  for (let fi = 0; fi < 8; fi++) { Object.defineProperty(globalThis, String(fi), { get(){ const ifs=globalThis.document?globalThis.document.querySelectorAll('iframe'):[]; return ifs[fi]?ifs[fi].contentWindow:undefined; }, configurable: true }); }\n"
        "  const setupDocExtras = (dObj) => {\n"
        "    dObj.fonts = { ready: Promise.resolve(), load: () => Promise.resolve([]), add(){}, delete(){}, clear(){}, check(){ return true; }, size: 0 };\n"
        "    dObj.createAttribute = function(n){ if(arguments.length<1) throw new TypeError(); const raw=String(n); if(!raw||/[\\t\\n\\f\\r \\0\\/>=]/.test(raw)) throw new DOMException('Invalid attribute name','InvalidCharacterError'); const nm=(this.contentType==='text/html')?raw.toLowerCase():raw; const a=new Attr(nm); Object.defineProperty(a,'ownerDocument',{value:this,writable:true,configurable:true}); return a; };\n"
        "    dObj.createRange = function(){ return new Range(this); };\n"
        "    dObj.createEvent = iface => {\n"
        "      const low = String(iface||'').toLowerCase();\n"
        "      if (low === 'customevent') return new globalThis.CustomEvent('');\n"
        "      if (low === 'mouseevent' || low === 'mouseevents') return new globalThis.MouseEvent('');\n"
        "      if (low === 'uievent' || low === 'uievents') return new globalThis.UIEvent('');\n"
        "      return new globalThis.Event('');\n"
        "    };\n"
        "    Object.defineProperty(dObj, 'styleSheets', { get(){ const ss=[]; for(const el of dObj.querySelectorAll('style')) if(el.sheet) ss.push(el.sheet); return ss; }, configurable: true });\n"
        "    dObj.adoptedStyleSheets = [];\n"
        "    Object.defineProperty(dObj, 'implementation', { get(){\n"
        "      const doc = this;\n"
        "      if (!doc._impl) { doc._impl = Object.create(DOMImplementation.prototype); doc._impl._doc = doc; }\n"
        "      return doc._impl;\n"
        "    }, configurable: true });\n"
        "  };\n"
        "  setupDocExtras(document); setupDocExtras(ddProto);\n"
        "  globalThis.MutationRecord = class MutationRecord { constructor(){ throw new TypeError('Illegal constructor'); } };\n"
        "  globalThis._gravityBindId = id => {\n"
        "    if (id && !(id in globalThis)) {\n"
        "      Object.defineProperty(globalThis, id, { get(){ const found = globalThis.document.getElementById(id); return found || undefined; }, set(v){ Object.defineProperty(globalThis, id, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "    }\n"
        "  };\n"
        "  globalThis._gravitySyncIds = function(){\n"
        "    if (!globalThis.document || !globalThis.document.querySelectorAll) return;\n"
        "    for (const el of globalThis.document.querySelectorAll('[id]')) {\n"
        "      globalThis._gravityBindId(el.getAttribute('id'));\n"
        "    }\n"
        "    Object.defineProperty(globalThis.document, 'scrollingElement', { get(){ return globalThis.document.documentElement || globalThis.document.body; }, configurable: true });\n"
        "    if (globalThis.HTMLDialogElement) {\n"
        "      globalThis.HTMLDialogElement.prototype.show = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); this.setAttribute('open', ''); };\n"
        "      globalThis.HTMLDialogElement.prototype.showModal = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, true); this.setAttribute('open', ''); };\n"
        "      globalThis.HTMLDialogElement.prototype.close = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); this.removeAttribute('open'); };\n"
        "    }\n"
        "    for (const el of globalThis.document.querySelectorAll('img[name],form[name],embed[name],iframe[name],object[name]')) {\n"
        "      const nm = el.getAttribute('name');\n"
        "      if (nm && !(nm in globalThis)) {\n"
        "        Object.defineProperty(globalThis, nm, { get(){ const found = globalThis.document.getElementById(nm); if (found) return found; const list = globalThis.document.querySelectorAll('img[name],form[name],embed[name],iframe[name],object[name]'); for(const c of list) if(c.getAttribute('name')===nm) return c; return undefined; }, set(v){ Object.defineProperty(globalThis, nm, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "  if (globalThis.HTMLScriptElement) Object.defineProperty(globalThis.HTMLScriptElement.prototype, 'text', { get(){ return this.textContent; }, set(v){ this.textContent = v==null?'':String(v); }, configurable: true });\n"
        "  if (globalThis.HTMLOptionElement) {\n"
        "    const optSel = new WeakMap();\n"
        "    const findOptSelect = opt => { let p=opt.parentNode; if(p&&p.localName==='optgroup') p=p.parentNode; return (p&&p.localName==='select')?p:null; };\n"
        "    const selectOpts = sel => Array.from(sel.querySelectorAll('option'));\n"
        "    Object.defineProperty(globalThis.HTMLOptionElement.prototype, 'selected', {\n"
        "      get(){ const sel=findOptSelect(this); if(sel){ const opts=selectOpts(sel); if(optSel.has(sel)){ return optSel.get(sel)===this; } const exp=opts.find(o=>o.hasAttribute('selected')); if(exp) return exp===this; return opts[0]===this; } if(optSel.has(this)) return optSel.get(this); if(this._wasSelected!==undefined) return this._wasSelected; return this.hasAttribute('selected'); },\n"
        "      set(v){ const b=!!v; const sel=findOptSelect(this); if(sel){ if(b) optSel.set(sel, this); else if(optSel.get(sel)===this) optSel.delete(sel); } optSel.set(this, b); },\n"
        "      configurable: true\n"
        "    });\n"
        "    if (globalThis.HTMLSelectElement) {\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'options', { get(){ return this.querySelectorAll('option'); }, configurable: true });\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'length', { get(){ return this.options.length; }, configurable: true });\n"
        "      globalThis.HTMLSelectElement.prototype.item = function(i){ return this.options[i]||null; };\n"
        "      globalThis.HTMLSelectElement.prototype[Symbol.iterator] = function*(){ yield* this.options; };\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'selectedIndex', { get(){ const opts=selectOpts(this); for(let i=0;i<opts.length;i++) if(opts[i].selected) return i; return -1; }, set(idx){ const opts=selectOpts(this); const i=idx|0; if(i>=0&&i<opts.length) optSel.set(this, opts[i]); }, configurable: true });\n"
        "      Object.defineProperty(globalThis.HTMLSelectElement.prototype, 'selectedOptions', { get(){ const opts=selectOpts(this).filter(o=>o.selected); return Object.assign(opts, { item(i){ return this[i]||null; } }); }, configurable: true });\n"
        "    }\n"
        "  }\n"
        "  globalThis._gravitySyncIds();\n"
        "})(_gravityElProto, _gravityDetachedDocProto);";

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
        "  const wfPending = new Map(); let nextWfId = 1;\n"
        "  globalThis.fetch = function(input, init){\n"
        "    const req = (input instanceof Request) ? input : new Request(input, init);\n"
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
        "      nativeFetch(req.url, { method: req.method, body: req.body }).then(raw => {\n"
        "        if (aborted) return;\n"
        "        raw.text().then(t => { if(!aborted) resolve(new Response(t, { status: raw.status })); }, reject);\n"
        "      }, err => { if(!aborted) reject(err); });\n"
        "    });\n"
        "  };\n"
        "  const origAdd = globalThis.addEventListener; const origRem = globalThis.removeEventListener;\n"
        "  const winChLs = { message: [], popstate: [] };\n"
        "  const winEvLs = Object.create(null);\n"
        "  globalThis.addEventListener = function(t, fn, o){ if(!fn) return; if(t==='message'||t==='popstate'){ if(typeof fn==='function') winChLs[t].push(fn); return; } const k=String(t), cap=!!(typeof o==='object'&&o?o.capture:o), once=!!(typeof o==='object'&&o&&o.once); if(!winEvLs[k]) winEvLs[k]=[]; if(!winEvLs[k].some(x=>x.fn===fn&&x.cap===cap)) winEvLs[k].push({fn,cap,once}); if(k==='load'||k==='pageshow') origAdd(t, fn, o); };\n"
        "  globalThis.removeEventListener = function(t, fn, o){ const k=String(t), cap=!!(typeof o==='object'&&o?o.capture:o); if(winEvLs[k]) winEvLs[k]=winEvLs[k].filter(x=>x.fn!==fn||x.cap!==cap); if(k==='load'||k==='pageshow') origRem(t, fn, o); };\n"
        "  globalThis._gravityDispatchWindow = function(ev, targ, phase){\n"
        "    if(ev._stopped) return true;\n"
        "    const ls=(winEvLs[ev.type]||[]).slice(); const wantCap=(phase===1);\n"
        "    for(const l of ls){ if(ev._stopped_imm) break; if(l.cap!==wantCap) continue; if(l.once) globalThis.removeEventListener(ev.type, l.fn, l.cap); ev.eventPhase=(targ===globalThis)?2:phase; ev.currentTarget=globalThis; if(typeof l.fn==='function') l.fn.call(globalThis, ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); }\n"
        "    return !!ev._stopped;\n"
        "  };\n"
        "  globalThis._gravityDetachedAddListener = function(t, fn, o){ if(!fn) return; if(!this._detLs) this._detLs=Object.create(null); const k=String(t), cap=!!(typeof o==='object'&&o?o.capture:o), once=!!(typeof o==='object'&&o&&o.once); if(!this._detLs[k]) this._detLs[k]=[]; if(!this._detLs[k].some(x=>x.fn===fn&&x.cap===cap)) this._detLs[k].push({fn,cap,once}); };\n"
        "  globalThis._gravityDetachedRemoveListener = function(t, fn, o){ if(!this._detLs||!this._detLs[t]) return; const cap=!!(typeof o==='object'&&o?o.capture:o); this._detLs[t]=this._detLs[t].filter(x=>x.fn!==fn||x.cap!==cap); };\n"
        "  globalThis._gravityDetachedDispatch = function(ev){ if(!ev||ev._dispatching) throw new DOMException('InvalidStateError','InvalidStateError'); ev._dispatching=true; ev.target=this; ev.srcElement=this; const path=[]; let cur=this; while(cur){ path.push(cur); cur=cur.parentNode; } ev._cp=path; for(let i=path.length-1;i>0&&!ev._stopped;i--){ const n=path[i]; ev.eventPhase=1; ev.currentTarget=n; const ls=(n._detLs&&n._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(l.cap){ if(l.once) n.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(n,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } } if(!ev._stopped){ ev.eventPhase=2; ev.currentTarget=this; const ls=(this._detLs&&this._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(l.once) this.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(this,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } if(ev.bubbles){ for(let i=1;i<path.length&&!ev._stopped;i++){ const n=path[i]; ev.eventPhase=3; ev.currentTarget=n; const ls=(n._detLs&&n._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(!l.cap){ if(l.once) n.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(n,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } } } ev.currentTarget=null; ev.eventPhase=0; ev._dispatching=false; return !ev.defaultPrevented; };\n"
        "  let winOnLoad = null; let onloadHooked = false;\n"
        "  Object.defineProperty(globalThis, 'onload', {\n"
        "    get(){ return winOnLoad; },\n"
        "    set(fn){ winOnLoad = (typeof fn === 'function') ? fn : null; if (!onloadHooked) { onloadHooked = true; origAdd('load', function(ev){ if(typeof winOnLoad==='function') winOnLoad.call(globalThis, ev); }); } },\n"
        "    configurable: true\n"
        "  });\n"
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
        "  for (const hn of ['HTMLVideoElement','HTMLAudioElement']) { globalThis[hn] = class extends globalThis.HTMLMediaElement {}; }\n"
        "  for (const hn of ['HTMLHtmlElement','HTMLHeadElement','HTMLBodyElement','HTMLFrameSetElement','HTMLDivElement','HTMLSpanElement','HTMLParagraphElement','HTMLAnchorElement','HTMLAreaElement','HTMLLinkElement','HTMLImageElement','HTMLIFrameElement','HTMLScriptElement','HTMLStyleElement','HTMLInputElement','HTMLTextAreaElement','HTMLButtonElement','HTMLFormElement','HTMLTableElement','HTMLTemplateElement','HTMLTitleElement','HTMLMetaElement','HTMLBaseElement','HTMLOutputElement','HTMLUListElement','HTMLOListElement','HTMLDListElement','HTMLPreElement','HTMLQuoteElement','HTMLHRElement','HTMLBRElement','HTMLCanvasElement','HTMLSelectElement','HTMLOptionElement','HTMLOptGroupElement','HTMLLabelElement','HTMLFieldSetElement','HTMLLegendElement','HTMLSourceElement','HTMLTrackElement','HTMLObjectElement','HTMLEmbedElement','HTMLMapElement','HTMLModElement','HTMLTableCaptionElement','HTMLTableColElement','HTMLTableRowElement','HTMLTableSectionElement','HTMLTableCellElement','HTMLDataElement','HTMLDataListElement','HTMLDetailsElement','HTMLDialogElement','HTMLMeterElement','HTMLPictureElement','HTMLProgressElement','HTMLSlotElement','HTMLTimeElement','HTMLHeadingElement']) { globalThis[hn] = class extends globalThis.HTMLElement {}; }\n"
        "  globalThis.SVGElement = class SVGElement extends globalThis.Element {};\n"
        "  globalThis.DOMRect = DOMRectReadOnly;\n"
        "  globalThis.NodeList = globalThis._gravityNodeList || Array; globalThis.HTMLCollection = globalThis._gravityHTMLCollection || Array;\n"
        "  const _selObj = { _rs: [], get rangeCount(){ return this._rs.length; }, get isCollapsed(){ return this._rs.length===0 || this._rs[0].collapsed; }, get anchorNode(){ return this._rs[0]?this._rs[0].startContainer:null; }, get anchorOffset(){ return this._rs[0]?this._rs[0].startOffset:0; }, get focusNode(){ return this._rs[0]?this._rs[0].endContainer:null; }, get focusOffset(){ return this._rs[0]?this._rs[0].endOffset:0; }, getRangeAt(i){ if(i<0||i>=this._rs.length) throw new DOMException('IndexSizeError','IndexSizeError'); return this._rs[i]; }, addRange(r){ if(r) this._rs=[r]; }, removeAllRanges(){ this._rs=[]; }, collapse(n,o=0){ const r=document.createRange(); r.setStart(n,o); this._rs=[r]; }, collapseToStart(){ if(this._rs[0]) this._rs[0].collapse(true); }, collapseToEnd(){ if(this._rs[0]) this._rs[0].collapse(false); }, toString(){ return this._rs[0]?this._rs[0].toString():''; } };\n"
        "  globalThis.getSelection = () => _selObj; document.getSelection = () => _selObj; _gravityDetachedDocProto.getSelection = () => _selObj;\n"
        "  globalThis.StaticRange = class StaticRange { constructor(init){ if(!init||!init.startContainer||!init.endContainer||init.startOffset===undefined||init.endOffset===undefined) throw new TypeError(); if(init.startContainer.nodeType===2||init.startContainer.nodeType===10||init.endContainer.nodeType===2||init.endContainer.nodeType===10) throw new DOMException('InvalidNodeTypeError','InvalidNodeTypeError'); this.startContainer=init.startContainer; this.startOffset=init.startOffset>>>0; this.endContainer=init.endContainer; this.endOffset=init.endOffset>>>0; this.collapsed=(this.startContainer===this.endContainer&&this.startOffset===this.endOffset); } };\n"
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
        "  globalThis.CSS = { supports(a, b){ if (arguments.length >= 2) return !!globalThis._gravityCssSupportsProp(_toKebabCss(a), String(b)); return !!globalThis._gravityCssSupportsCond(String(a)); }, escape: _cssEscape };\n"
  "  globalThis.NodeFilter = { SHOW_ALL:4294967295, SHOW_ELEMENT:1, SHOW_ATTRIBUTE:2, SHOW_TEXT:4, SHOW_CDATA_SECTION:8, SHOW_ENTITY_REFERENCE:16, SHOW_ENTITY:32, SHOW_PROCESSING_INSTRUCTION:64, SHOW_COMMENT:128, SHOW_DOCUMENT:256, SHOW_DOCUMENT_TYPE:512, SHOW_DOCUMENT_FRAGMENT:1024, SHOW_NOTATION:2048, FILTER_ACCEPT:1, FILTER_REJECT:2, FILTER_SKIP:3 };\n"
        /* CSSOM offsetParent is bound natively on Element.prototype via C++ host.get_offset_metrics */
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
        "  Object.defineProperty(ep, 'contentWindow', { get(){ const el=this; if(!el.isConnected || !el.ownerDocument || el.ownerDocument.defaultView===null) return null; if (!el._gravityCw) { el._gravityCw = Object.create(globalThis, { document:{ get(){ return el.contentDocument; }, configurable:true }, location:{ get(){ return { href: globalThis._gravityFrameUrl(el) }; }, configurable:true }, stop:{ value(){}, configurable:true }, postMessage:{ value(msg, to){ globalThis._gravityFramePost(el, false, msg, to); }, configurable:true } }); } return el._gravityCw; }, configurable: true });\n"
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
        "      if (kind===0) { const ev=new MessageEvent('message', {data:payload, origin:originStr||''}); if(typeof globalThis.onmessage==='function') globalThis.onmessage(ev); for(const fn of winChLs.message.slice()) fn(ev); }\n"
        "      else if (kind===1 && workerObj) { workerObj._deliver(payload); }\n"
        "      else if (kind===2) { if(payload && typeof payload==='object' && payload.__gw_fetch_res){ const fr=payload.__gw_fetch_res; const cb=wfPending.get(fr.id); if(cb){ wfPending.delete(fr.id); if(fr.ok) cb.resolve(new Response(fr.body||'', {status:fr.status||200})); else cb.reject(new Error('Fetch blocked/failed')); } return; } const ev=new MessageEvent('message', {data:payload}); if(typeof globalThis.onmessage==='function') globalThis.onmessage(ev); if(globalThis._workerMsgLs){ for(const fn of globalThis._workerMsgLs.slice()) fn(ev); } }\n"
        "      else if (kind===3) { if(originStr) syncLoc(originStr); const ev=new PopStateEvent('popstate', {state:payload}); if(typeof globalThis.onpopstate==='function') globalThis.onpopstate(ev); for(const fn of winChLs.popstate.slice()) fn(ev); }\n"
        "    }\n"
        "  );\n"
        "})(_gravityElProto);";
    JSValue br24 = JS_Eval(ctx, kPhase24BootJs.data(), kPhase24BootJs.size(),
                           "<gravity-boot-p24>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br24)) record_js_exception(vm);
    JS_FreeValue(ctx, br24);
    JSValue br_ex = JS_Eval(ctx, kBootDomExtrasJs.data(), kBootDomExtrasJs.size(),
                            "<gravity-boot-extras>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br_ex)) record_js_exception(vm);
    JS_FreeValue(ctx, br_ex);
    static constexpr std::string_view kBootDomTraversalJs =
        "(function(ddProto, ep){\n"
        "  const cpDesc = (src, dst, ks) => { for(const k of ks){ const d=Object.getOwnPropertyDescriptor(src,k); if(d) Object.defineProperty(dst,k,d); } };\n"
        "  cpDesc(ep, globalThis.Node.prototype, ['appendChild','removeChild','insertBefore','replaceChild','cloneNode','contains','normalize','isSameNode','isEqualNode','compareDocumentPosition','getRootNode','hasChildNodes','parentNode','parentElement','firstChild','lastChild','previousSibling','nextSibling','childNodes','textContent','nodeValue','ownerDocument','nodeType','nodeName','addEventListener','removeEventListener','dispatchEvent']);\n"
        "  cpDesc(ep, globalThis.CharacterData.prototype, ['data','length','substringData','appendData','insertData','deleteData','replaceData','before','after','replaceWith','remove','previousElementSibling','nextElementSibling']);\n"
        "  cpDesc(ep, globalThis.Text.prototype, ['splitText','wholeText']);\n"
        "  cpDesc(ep, globalThis.DocumentType.prototype, ['name','publicId','systemId','before','after','replaceWith','remove']);\n"
        "  cpDesc(ep, globalThis.ProcessingInstruction.prototype, ['target']);\n"
        "  cpDesc(ep, globalThis.DocumentFragment.prototype, ['children','firstElementChild','lastElementChild','childElementCount','querySelector','querySelectorAll','getElementById','append','prepend','replaceChildren','moveBefore']);\n"
        "  globalThis.ShadowRoot = class ShadowRoot extends globalThis.DocumentFragment {};\n"
        "  cpDesc(ep, globalThis.ShadowRoot.prototype, ['innerHTML','host','mode']);\n"
        "  for (const pk of ['target','data','length','wholeText','name','publicId','systemId','host','mode']) delete ep[pk];\n"
        "  const _linkUrlProp = part => ({ get(){ try { const u = new URL(this.getAttribute('href')||'', globalThis._gravityCurHref?globalThis._gravityCurHref():'https://wpt.test/'); return u[part]||''; } catch(_) { return ''; } }, set(v){ try { const base = globalThis._gravityCurHref?globalThis._gravityCurHref():'https://wpt.test/'; const u = new URL(this.getAttribute('href')||base, base); const s = String(v); if(part==='pathname'){ const p = s.startsWith('/') ? s : ('/'+s); const n = new URL(u.protocol+'//'+u.host+p+u.search+u.hash); this.setAttribute('href', n.href); } else { u[part] = s; this.setAttribute('href', u.href); } } catch(_) {} }, configurable: true });\n"
        "  for (const ap of [globalThis.HTMLAnchorElement && globalThis.HTMLAnchorElement.prototype, globalThis.HTMLAreaElement && globalThis.HTMLAreaElement.prototype]) {\n"
        "    if (ap) for (const part of ['protocol','host','hostname','port','pathname','search','hash','origin']) Object.defineProperty(ap, part, _linkUrlProp(part));\n"
        "  }\n"
        "  (function(){\n"
        "    const BEZIER_EPS = 1e-7, BEZIER_BISECT = 24, MS_PER_SEC = 1000;\n"
        "    const NONNEG_PROPS = new Set(['flex-grow','flex-shrink','width','height','min-width','max-width','min-height','max-height','padding-top','padding-right','padding-bottom','padding-left','row-gap','column-gap','font-size','border-top-width','border-right-width','border-bottom-width','border-left-width']);\n"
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
        "      if (s === 'ease') return evalCubicBezier(0.25, 0.1, 0.25, 1.0, p);\n"
        "      if (s === 'ease-in') return evalCubicBezier(0.42, 0.0, 1.0, 1.0, p);\n"
        "      if (s === 'ease-out') return evalCubicBezier(0.0, 0.0, 0.58, 1.0, p);\n"
        "      if (s === 'ease-in-out') return evalCubicBezier(0.42, 0.0, 0.58, 1.0, p);\n"
        "      let m = s.match(/^cubic-bezier\\(([^)]+)\\)$/);\n"
        "      if (m) { const a = m[1].split(',').map(Number); if (a.length === 4 && a.every(isFinite)) return evalCubicBezier(a[0], a[1], a[2], a[3], p); }\n"
        "      m = s.match(/^steps\\(\\s*(\\d+)\\s*(?:,\\s*([a-z-]+))?\\s*\\)$/);\n"
        "      if (m) { const n = Math.max(1, parseInt(m[1], 10)); const jt = m[2] || 'end'; const step = (jt === 'start' || jt === 'jump-start') ? Math.ceil(p*n)/n : Math.floor(p*n)/n; return Math.max(0, Math.min(1, step)); }\n"
        "      return p;\n"
        "    };\n"
        "    const parseColorVal = v => { const s=String(v).trim().toLowerCase(); if(NAMED_COLORS[s]) return NAMED_COLORS[s]; let m=s.match(/^rgb\\(([^)]+)\\)$/); if(m){ const p=m[1].split(',').map(Number); return [p[0],p[1],p[2],1]; } m=s.match(/^rgba\\(([^)]+)\\)$/); if(m){ const p=m[1].split(',').map(Number); return p; } return null; };\n"
        "    const parseDimVal = v => { const s=String(v).trim(); if(s==='0') return {num:0, unit:''}; const m=s.match(/^(-?\\d*\\.?\\d+(?:e-?\\d+)?)(px|%|em|rem|fr)?$/i); return m ? { num: parseFloat(m[1]), unit: (m[2]||'').toLowerCase() } : null; };\n"
        "    const fmtNum = v => { const r = Math.round(v*10000)/10000; return String(Object.is(r, -0) ? 0 : r); };\n"
        "    const interpVal = (prop, fromStr, toStr, p) => {\n"
        "      if (fromStr === toStr) return fromStr;\n"
        "      const c0 = parseColorVal(fromStr), c1 = parseColorVal(toStr);\n"
        "      if (c0 && c1) {\n"
        "        const a = Math.max(0, Math.min(1, c0[3] + p*(c1[3]-c0[3]))); const r = Math.max(0, Math.min(255, Math.round(c0[0] + p*(c1[0]-c0[0])))); const g = Math.max(0, Math.min(255, Math.round(c0[1] + p*(c1[1]-c0[1])))); const b = Math.max(0, Math.min(255, Math.round(c0[2] + p*(c1[2]-c0[2]))));\n"
        "        return a >= 1 ? `rgb(${r}, ${g}, ${b})` : `rgba(${r}, ${g}, ${b}, ${fmtNum(a)})`;\n"
        "      }\n"
        "      const d0 = parseDimVal(fromStr), d1 = parseDimVal(toStr);\n"
        "      if (d0 && d1 && (d0.unit === d1.unit || d0.num === 0 || d1.unit === 0)) {\n"
        "        const unit = d0.unit || d1.unit;\n"
        "        let val = d0.num + p*(d1.num - d0.num);\n"
        "        if (prop === 'opacity') val = Math.max(0, Math.min(1, val));\n"
        "        else if (NONNEG_PROPS.has(prop)) val = Math.max(0, val);\n"
        "        if (INT_PROPS.has(prop)) val = Math.round(val);\n"
        "        return fmtNum(val) + unit;\n"
        "      }\n"
        "      const fp = String(fromStr).trim().split(/\\s+/), tp = String(toStr).trim().split(/\\s+/);\n"
        "      if (fp.length > 1 && fp.length === tp.length) {\n"
        "        const out = []; for (let i = 0; i < fp.length; i++) out.push(interpVal(prop, fp[i], tp[i], p));\n"
        "        return out.join(' ');\n"
        "      }\n"
        "      return p < 0.5 ? fromStr : toStr;\n"
        "    };\n"
    "    let cachedStyleKey = '', kfCache = new Map();\n"
    "    const findKeyframes = name => {\n"
    "      if (!name || name === 'none' || !document || !document.querySelectorAll) return null;\n"
    "      const styles = document.querySelectorAll('style');\n"
    "      let sig = ''; for (const st of styles) sig += String((st.textContent||'').length) + ';';\n"
    "      if (sig !== cachedStyleKey) {\n"
    "        kfCache.clear();\n"
    "        for (const st of styles) {\n"
    "          const txt = st.textContent || ''; let pos = 0;\n"
    "          while (pos < txt.length) {\n"
    "            const idx = txt.indexOf('@keyframes', pos); if (idx < 0) break;\n"
    "            const lb = txt.indexOf('{', idx); if (lb < 0) break;\n"
    "            const nm = txt.slice(idx + 10, lb).trim();\n"
    "            let d = 1, j = lb + 1;\n"
    "            while (j < txt.length && d > 0) { if (txt[j] === '{') d++; else if (txt[j] === '}') d--; j++; }\n"
    "            const stops = []; const bRx = /([^{}]+)\\{([^{}]*)\\}/g; let bm; const bodyTxt = txt.slice(lb + 1, j - 1);\n"
    "            while ((bm = bRx.exec(bodyTxt)) !== null) {\n"
    "              const body = {}; for (const decl of bm[2].split(';')) { const ci = decl.indexOf(':'); if (ci > 0) body[toKebab(decl.slice(0,ci).trim())] = decl.slice(ci+1).trim(); }\n"
    "              for (const sp of bm[1].split(',')) { const k = sp.trim().toLowerCase(); const off = k==='from'?0:(k==='to'?1:(k.endsWith('%')?parseFloat(k)/100:NaN)); if (isFinite(off)) stops.push({offset:off, props:body}); }\n"
    "            }\n"
    "            kfCache.set(nm, stops.sort((a,b)=>a.offset-b.offset));\n"
    "            pos = j;\n"
    "          }\n"
    "        }\n"
    "        cachedStyleKey = sig;\n"
    "      }\n"
    "      return kfCache.get(name) || null;\n"
    "    };\n"
    "    let cachedInitMap = null;\n"
    "    const getInitVal = pr => {\n"
    "      if (!cachedInitMap && document && document.createElement) {\n"
    "        cachedInitMap = new Map();\n"
    "        const d = document.createElement('div');\n"
    "        const cs = globalThis.getComputedStyle ? globalThis.getComputedStyle(d) : null;\n"
    "        if (cs) cachedInitMap._cs = cs;\n"
    "      }\n"
    "      if (cachedInitMap && cachedInitMap._cs) return cachedInitMap._cs.getPropertyValue(pr);\n"
    "      return '';\n"
    "    };\n"
    "    const resolveKw = (el, pr, v, under) => {\n"
    "      if (v === 'initial') return getInitVal(pr);\n"
    "      if (v === 'inherit' && el && el.parentElement) return globalThis.getComputedStyle(el.parentElement).getPropertyValue(pr);\n"
    "      if (v === 'unset' || v === 'revert' || v === 'revert-layer') return getInitVal(pr);\n"
    "      return v;\n"
    "    };\n"
    "    const isKw = v => v==='inherit'||v==='initial'||v==='unset'||v==='revert'||v==='revert-layer';\n"
    "    const animMap = new WeakMap(); const transMap = new WeakMap(); const snapMap = new WeakMap();\n"
    "    const getArr = (wm, el) => { let a = wm.get(el); if (!a) { a = []; wm.set(el, a); } return a; };\n"
    "    globalThis._gravityOnStyleSet = (el, prop, nextRaw) => {\n"
    "      const snap = snapMap.get(el); if (!snap) return;\n"
    "      const tp = el.style.getPropertyValue('transition-property');\n"
    "      const td = parseTimeMs(el.style.getPropertyValue('transition-duration'));\n"
    "      if (!td || td <= 0) return;\n"
    "      const tps = tp ? tp.split(',').map(x=>x.trim()) : ['all'];\n"
    "      if (!tps.includes('all') && !tps.includes(prop)) return;\n"
    "      const prev = snap.has(prop) ? snap.get(prop) : '';\n"
    "      const delay = parseTimeMs(el.style.getPropertyValue('transition-delay'));\n"
    "      const easing = el.style.getPropertyValue('transition-timing-function') || 'ease';\n"
    "      const trs = getArr(transMap, el);\n"
    "      const idx = trs.findIndex(t=>t.prop===prop); const rec = { prop, from: prev, to: nextRaw, dur: td, delay, easing };\n"
    "      if (idx >= 0) trs[idx] = rec; else trs.push(rec);\n"
    "    };\n"
    "    ep.animate = function(keyframes, opts) {\n"
    "      const o = (typeof opts === 'number') ? { duration: opts } : (opts || {});\n"
    "      const dur = Number(o.duration || 0); const delay = Number(o.delay || 0); const easing = o.easing || 'linear';\n"
    "      const kfs = Array.isArray(keyframes) ? keyframes.slice() : [];\n"
    "      const norm = kfs.map((kf, idx) => {\n"
    "        const pObj = {}; let off = (kf.offset !== undefined && kf.offset !== null) ? Number(kf.offset) : (kfs.length > 1 ? idx/(kfs.length-1) : 1);\n"
    "        for (const k of Object.keys(kf)) { if (k !== 'offset' && k !== 'easing' && k !== 'composite') pObj[toKebab(k)] = String(kf[k]); }\n"
    "        return { offset: off, easing: kf.easing || easing, props: pObj };\n"
    "      }).sort((a,b)=>a.offset-b.offset);\n"
    "      const anim = { currentTime: 0, startTime: 0, playState: 'running', playbackRate: 1, id: o.id || '', finished: Promise.resolve(), ready: Promise.resolve(),\n"
    "        _dur: dur, _delay: delay, _easing: easing, _kfs: norm,\n"
    "        pause(){ this.playState='paused'; }, play(){ this.playState='running'; },\n"
    "        cancel(){ const a=animMap.get(this._el); if(a){ const i=a.indexOf(this); if(i>=0) a.splice(i,1); } this.playState='idle'; },\n"
    "        finish(){ this.currentTime = dur + delay; this.playState='finished'; },\n"
    "        effect: { getTiming(){ return o; }, getComputedTiming(){ return { duration: dur, delay, fill: o.fill||'none' }; }, getKeyframes(){ return norm; } },\n"
    "        _el: this };\n"
    "      getArr(animMap, this).push(anim);\n"
    "      return anim;\n"
    "    };\n"
    "    ep.getAnimations = function(){ return (animMap.get(this)||[]).slice(); };\n"
    "    globalThis._gravityOverlayCS = (el, map, keys) => {\n"
    "      snapMap.set(el, new Map(map));\n"
    "      const setOut = (k, v) => { if (!map.has(k)) keys.push(k); map.set(k, v); };\n"
    "      const trs = transMap.get(el);\n"
    "      if (trs) { for (const tr of trs) { if (!tr.dur) continue; const rawT = (-tr.delay)/tr.dur; if (rawT >= 0 && rawT < 1) { const p = evalEasing(tr.easing, rawT); const compTo = map.has(tr.prop)?map.get(tr.prop):''; const toV = (!tr.to || isKw(tr.to)) ? compTo : (parseColorVal(compTo)&&!parseColorVal(tr.to)?compTo:tr.to); setOut(tr.prop, interpVal(tr.prop, tr.from, toV, p)); } } }\n"
    "      const aname = el.style ? el.style.getPropertyValue('animation-name') : '';\n"
    "      if (aname && aname !== 'none') {\n"
    "        const stops = findKeyframes(aname);\n"
    "        const dur = parseTimeMs(el.style.getPropertyValue('animation-duration'));\n"
    "        const delay = parseTimeMs(el.style.getPropertyValue('animation-delay'));\n"
    "        const ease = el.style.getPropertyValue('animation-timing-function') || 'ease';\n"
    "        if (stops && dur > 0) {\n"
    "          const rawT = Math.max(0, Math.min(1, (-delay)/dur));\n"
    "          const p = evalEasing(ease, rawT);\n"
    "          const fStop = stops[0]; const tStop = stops[stops.length - 1];\n"
    "          const allP = new Set([...Object.keys(fStop.props), ...Object.keys(tStop.props)]);\n"
    "          for (const pr of allP) { const under = map.has(pr)?map.get(pr):''; let v0 = (fStop.offset === 0 && pr in fStop.props) ? fStop.props[pr] : under; let v1 = (tStop.offset === 1 && pr in tStop.props) ? tStop.props[pr] : ((stops.length === 1 && fStop.offset === 1 && pr in fStop.props) ? fStop.props[pr] : under); if (isKw(v0)) v0 = resolveKw(el, pr, v0, under); if (isKw(v1)) v1 = resolveKw(el, pr, v1, under); setOut(pr, interpVal(pr, v0, v1, p)); }\n"
    "        }\n"
    "      }\n"
    "      const wa = animMap.get(el);\n"
    "      if (wa) {\n"
    "        for (const a of wa) {\n"
    "          if (!a._dur || a._kfs.length === 0) continue;\n"
    "          const rawT = Math.max(0, Math.min(1, (a.currentTime - a._delay)/a._dur));\n"
    "          const p = evalEasing(a._easing, rawT);\n"
    "          const k0 = a._kfs[0], k1 = a._kfs[a._kfs.length - 1];\n"
    "          const allP = new Set([...Object.keys(k0.props), ...Object.keys(k1.props)]);\n"
    "          for (const pr of allP) {\n"
    "            const under = map.has(pr) ? map.get(pr) : '';\n"
    "            let v0 = (k0.offset === 0 && pr in k0.props) ? k0.props[pr] : under;\n"
    "            let v1 = (k1.offset === 1 && pr in k1.props) ? k1.props[pr] : ((a._kfs.length === 1 && k0.offset === 1 && pr in k0.props) ? k0.props[pr] : under);\n"
    "            if (isKw(v0)) v0 = resolveKw(el, pr, v0, under);\n"
    "            if (isKw(v1)) v1 = resolveKw(el, pr, v1, under);\n"
    "            setOut(pr, interpVal(pr, v0, v1, p));\n"
    "          }\n"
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
        "      if (typeof f === 'function') { r = f(n); }\n"
        "      else { const fn = f.acceptNode; if (typeof fn !== 'function') throw new TypeError('Filter has no acceptNode'); r = fn.call(f, n); }\n"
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
        "  Object.defineProperty(TreeWalker.prototype, Symbol.toStringTag, { value: 'TreeWalker', configurable: true });\n"
        "  const activeNIs = [];\n"
        "  const isIncDescNI = (anc, n) => { let c=n; while(c){ if(c===anc) return true; c=c.parentNode; } return false; };\n"
        "  globalThis._gravityOnNodeMove = node => {\n"
        "    for (const ni of activeNIs) {\n"
        "      if (!ni.root || ni.root === node || !isIncDescNI(ni.root, node) || !isIncDescNI(node, ni.referenceNode)) continue;\n"
        "      if (ni.pointerBeforeReferenceNode) {\n"
        "        let nxt = node;\n"
        "        while (nxt === node || isIncDescNI(node, nxt)) {\n"
        "          if (nxt.firstChild && nxt !== node) nxt = nxt.firstChild;\n"
        "          else {\n"
        "            let c = nxt; let moved = false;\n"
        "            while (c && c !== ni.root) { if (c.nextSibling) { nxt = c.nextSibling; moved = true; break; } c = c.parentNode; }\n"
        "            if (!moved) { nxt = null; break; }\n"
        "          }\n"
        "        }\n"
        "        if (nxt) { ni.referenceNode = nxt; } else { let p = node.previousSibling; if (p) { while (p.lastChild) p = p.lastChild; ni.referenceNode = p; } else { ni.referenceNode = node.parentNode || ni.root; } ni.pointerBeforeReferenceNode = false; }\n"
        "      } else {\n"
        "        let p = node.previousSibling; if (p) { while (p.lastChild) p = p.lastChild; ni.referenceNode = p; } else { ni.referenceNode = node.parentNode || ni.root; }\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "  class NodeIterator {\n"
        "    constructor(root, what=0xFFFFFFFF, filter=null){ if(!root||!root.nodeType) throw new TypeError('NodeIterator root'); this.root=root; this.whatToShow=what>>>0; this.filter=filter||null; this.referenceNode=root; this.pointerBeforeReferenceNode=true; this._active=false; activeNIs.push(this); }\n"
        "    _tf(n){ return callFilter(this, n, this.whatToShow, this.filter); }\n"
        "    _pre(n){ if(!n) return null; if(n.firstChild) return n.firstChild; let c=n; while(c&&c!==this.root){ if(c.nextSibling) return c.nextSibling; c=c.parentNode; } return null; }\n"
        "    _prev(n){ if(!n||n===this.root) return null; if(n.previousSibling){ let c=n.previousSibling; while(c.lastChild) c=c.lastChild; return c; } return n.parentNode; }\n"
        "    nextNode(){ let n=this.referenceNode; let bef=this.pointerBeforeReferenceNode; while(true){ if(bef){ bef=false; } else { n=this._pre(n); if(!n) return null; } const r=this._tf(n); if(r===NF.FILTER_ACCEPT){ this.referenceNode=n; this.pointerBeforeReferenceNode=false; return n; } } }\n"
        "    previousNode(){ let n=this.referenceNode; let bef=this.pointerBeforeReferenceNode; while(true){ if(!bef){ bef=true; } else { n=this._prev(n); if(!n) return null; } const r=this._tf(n); if(r===NF.FILTER_ACCEPT){ this.referenceNode=n; this.pointerBeforeReferenceNode=true; return n; } } }\n"
        "    detach(){ const i=activeNIs.indexOf(this); if(i>=0) activeNIs.splice(i,1); }\n"
        "  }\n"
        "  Object.defineProperty(NodeIterator.prototype, Symbol.toStringTag, { value: 'NodeIterator', configurable: true });\n"
        "  globalThis.TreeWalker = TreeWalker; globalThis.NodeIterator = NodeIterator;\n"
        "  document.createTreeWalker = (r, w=0xFFFFFFFF, f=null) => new TreeWalker(r, w, f);\n"
        "  document.createNodeIterator = (r, w=0xFFFFFFFF, f=null) => new NodeIterator(r, w, f);\n"
        "  ddProto.createTreeWalker = document.createTreeWalker;\n"
        "  ddProto.createNodeIterator = document.createNodeIterator;\n"
        "  for (const k of Reflect.ownKeys(ddProto)) { if (!(k in globalThis.Document.prototype)) { const d = Object.getOwnPropertyDescriptor(ddProto, k); if (d) Object.defineProperty(globalThis.Document.prototype, k, d); } }\n"
        "  for (const inm of ['Event','CustomEvent','EventTarget','AbortController','AbortSignal','Node','Document','XMLDocument','DOMImplementation','DocumentFragment','ShadowRoot','MutationObserver','MutationRecord','ProcessingInstruction','DocumentType','Element','Attr','NamedNodeMap','CharacterData','Text','CDATASection','Comment','NodeIterator','TreeWalker','NodeFilter','NodeList','HTMLCollection','DOMTokenList','Range','StaticRange']) { if (inm in globalThis) Object.defineProperty(globalThis, inm, { value: globalThis[inm], writable: true, configurable: true, enumerable: false }); }\n"
        "})(_gravityDetachedDocProto, _gravityElProto);";
    JSValue br_tr = JS_Eval(ctx, kBootDomTraversalJs.data(), kBootDomTraversalJs.size(),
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
        for (auto* mw : vm->active_observers) {
            if (mw != nullptr) mw->vm = nullptr;
        }
        vm->active_observers.clear();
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
        for (auto& kv : vm->active_workers) JS_FreeValue(vm->ctx, kv.second);
        vm->active_workers.clear();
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
