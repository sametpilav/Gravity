#include "quickjs_internal.hpp"

namespace gravity::qjs {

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

std::string format_js_error_value(JSContext* ctx, JSValueConst exc) {
    static constexpr size_t kMaxStackFirstLineChars = 160U;
    const char* msg = JS_ToCString(ctx, exc);
    std::string out = (msg != nullptr) ? std::string(msg) : std::string("JSException");
    if (msg != nullptr) JS_FreeCString(ctx, msg);

    if (JS_IsObject(exc)) {
        JSValue st_v = JS_GetPropertyStr(ctx, exc, "stack");
        if (JS_IsString(st_v)) {
            const char* st = JS_ToCString(ctx, st_v);
            if (st != nullptr && st[0] != '\0') {
                std::string_view sv(st);
                while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\n')) {
                    sv.remove_prefix(1U);
                }
                const size_t eol = sv.find('\n');
                const std::string_view first_line = (eol != std::string_view::npos) ? sv.substr(0U, eol) : sv;
                if (!first_line.empty()) {
                    out.append(" [");
                    out.append(first_line.substr(0U, std::min<size_t>(first_line.size(), kMaxStackFirstLineChars)));
                    out.push_back(']');
                }
            }
            if (st != nullptr) JS_FreeCString(ctx, st);
        }
        JS_FreeValue(ctx, st_v);
    }
    return out;
}

void record_js_error_value(QuickJsVmState* vm, JSValueConst exc) {
    if (vm == nullptr || vm->ctx == nullptr || vm->adapter == nullptr) return;
    vm->adapter->last_error = format_js_error_value(vm->ctx, exc);
}

void record_js_exception(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr || vm->adapter == nullptr) return;
    JSValue exc = JS_GetException(vm->ctx);
    record_js_error_value(vm, exc);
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

std::string ascii_lower_str(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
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

namespace {

int quickjs_interrupt_handler(JSContext*, void* opaque) {
    auto* vm = static_cast<QuickJsVmState*>(opaque);
    if (vm == nullptr || !vm->has_eval_deadline) return 0;
    constexpr uint32_t kInterruptCheckMask = 0xFFU;
    if ((++vm->interrupt_ticks & kInterruptCheckMask) != 0U) return 0;
    return (std::chrono::steady_clock::now() > vm->eval_deadline) ? 1 : 0;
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


} /* namespace */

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

void eval_boot_script(QuickJsVmState* vm, std::string_view code, const char* filename) {
    if (vm == nullptr || vm->ctx == nullptr || code.empty()) return;
    JSValue r = JS_Eval(vm->ctx, code.data(), code.size(), filename, JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) record_js_exception(vm);
    JS_FreeValue(vm->ctx, r);
}

/* DOMException and Blob */
void append_core_boot_domexc_blob_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  globalThis.Blob = Blob;\n";
    out.append(kChunk);
}

/* DOMRectReadOnly, PopStateEvent, AbortSignal, AbortController, Headers */
void append_core_boot_p24_abort_headers_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "    keys(){ return this._m.keys(); }\n"
        "    values(){ return this._m.values(); }\n"
        "    forEach(cb, thisArg){ for(const [k,v] of this._m.entries()) cb.call(thisArg, v, k, this); }\n"
        "    [Symbol.iterator](){ return this._m.entries(); }\n"
        "  }\n";
    out.append(kChunk);
}

/* ReadableStream, Response, Request, fetch */
void append_core_boot_p24_fetch_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "      let hdrStr = '';\n"
        "      if (req.headers && typeof req.headers.forEach === 'function') {\n"
        "        req.headers.forEach((v, k) => { hdrStr += k + ': ' + v + '\\r\\n'; });\n"
        "      }\n"
        "      nativeFetch(req.url, { method: req.method, headers: hdrStr, body: req.body, credentials: req.credentials }).then(raw => {\n"
        "        if (aborted) return;\n"
        "        raw.arrayBuffer().then(ab => { if(!aborted) resolve(new Response(ab, { status: raw.status })); }, reject);\n"
        "      }, err => { if(!aborted) reject(err); });\n"
        "    });\n"
        "  };\n";
    out.append(kChunk);
}

/* Date.prototype.toLocaleDateString options support */
void append_core_boot_p24_date_locale_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (Date.prototype && typeof Date.prototype.toLocaleDateString === 'function') {\n"
        "    const _origToLocaleDate = Date.prototype.toLocaleDateString;\n"
        "    const _monthsLong = ['January','February','March','April','May','June','July','August','September','October','November','December'];\n"
        "    const _monthsShort = ['Jan','Feb','Mar','Apr','May','Jun','Jul','Aug','Sep','Oct','Nov','Dec'];\n"
        "    Date.prototype.toLocaleDateString = function(locales, opts) {\n"
        "      if (opts && typeof opts === 'object' && !Number.isNaN(this.getTime())) {\n"
        "        const m = this.getMonth(), d = this.getDate(), y = this.getFullYear();\n"
        "        const mStr = opts.month === 'long' ? _monthsLong[m] : (opts.month === 'short' ? _monthsShort[m] : (opts.month === '2-digit' ? String(m + 1).padStart(2, '0') : (opts.month === 'numeric' ? String(m + 1) : '')));\n"
        "        const dStr = opts.day === '2-digit' ? String(d).padStart(2, '0') : (opts.day === 'numeric' ? String(d) : '');\n"
        "        const yStr = opts.year === '2-digit' ? String(y).slice(-2) : (opts.year === 'numeric' ? String(y) : '');\n"
        "        if (mStr || dStr || yStr) {\n"
        "          if (opts.month === 'long' || opts.month === 'short') {\n"
        "            const md = [mStr, dStr].filter(Boolean).join(' ');\n"
        "            return yStr ? (md ? md + ', ' + yStr : yStr) : md;\n"
        "          }\n"
        "          return [mStr, dStr, yStr].filter(Boolean).join('/');\n"
        "        }\n"
        "      }\n"
        "      return _origToLocaleDate.apply(this, arguments);\n"
        "    };\n"
        "  }\n";
    out.append(kChunk);
}

/* location.hash and History API */
void append_core_boot_p24_location_history_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  const syncLoc = u => { if(!u) return; try { const resolved = new URL(String(u), curUrlStr); curUrlStr = resolved.href; const rh = (resolved.hash === '#') ? '' : String(resolved.hash || ''); if(globalThis.location) { globalThis.location.href = resolved.href; globalThis.location.hash = rh; } _syncLocFrag(); }catch(_){} };\n"
        "  globalThis.history = {\n"
        "    get length(){ return globalThis._gravityHistoryLen(); },\n"
        "    get state(){ return globalThis._gravityHistoryState(); },\n"
        "    pushState(s, _, u){ globalThis._gravityHistoryPush(s, _, u); syncLoc(u); },\n"
        "    replaceState(s, _, u){ globalThis._gravityHistoryReplace(s, _, u); syncLoc(u); },\n"
        "    go(d){ globalThis._gravityHistoryGo(d|0); },\n"
        "    back(){ globalThis._gravityHistoryGo(-1); },\n"
        "    forward(){ globalThis._gravityHistoryGo(1); }\n"
        "  };\n";
    out.append(kChunk);
}

/* MessageChannel, Worker, SharedWorker, ResizeObserver, IntersectionObserver, host hooks */
void append_core_boot_p24_workers_observers_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  );\n";
    static constexpr std::string_view kPerfChunk =
        "  /* W3C Performance Timeline Level 2 & Resource Timing Level 2 */\n"
        "  class PerformanceEntry {\n"
        "    constructor(name, entryType, startTime, duration){\n"
        "      this.name = String(name || '');\n"
        "      this.entryType = String(entryType || '');\n"
        "      this.startTime = Number(startTime) || 0;\n"
        "      this.duration = Number(duration) || 0;\n"
        "    }\n"
        "    toJSON(){ return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration }; }\n"
        "  }\n"
        "  class PerformanceResourceTiming extends PerformanceEntry {\n"
        "    constructor(name, startTime, duration, initiatorType){\n"
        "      super(name, 'resource', startTime, duration);\n"
        "      this.initiatorType = String(initiatorType || 'other');\n"
        "      this.nextHopProtocol = '';\n"
        "      this.fetchStart = this.startTime;\n"
        "      this.responseStart = this.startTime;\n"
        "      this.responseEnd = this.startTime + this.duration;\n"
        "      this.transferSize = 0;\n"
        "      this.encodedBodySize = 0;\n"
        "      this.decodedBodySize = 0;\n"
        "    }\n"
        "  }\n"
        "  class PerformanceMark extends PerformanceEntry {\n"
        "    constructor(name, startTime, detail){ super(name, 'mark', startTime, 0); this.detail = detail === undefined ? null : detail; }\n"
        "  }\n"
        "  class PerformanceMeasure extends PerformanceEntry {\n"
        "    constructor(name, startTime, duration, detail){ super(name, 'measure', startTime, duration); this.detail = detail === undefined ? null : detail; }\n"
        "  }\n"
        "  globalThis.PerformanceEntry = PerformanceEntry;\n"
        "  globalThis.PerformanceResourceTiming = PerformanceResourceTiming;\n"
        "  globalThis.PerformanceMark = PerformanceMark;\n"
        "  globalThis.PerformanceMeasure = PerformanceMeasure;\n"
        "  const _perfEntries = [];\n"
        "  const _perfObj = globalThis.performance;\n"
        "  if (_perfObj) {\n"
        "    const _now = () => (typeof _perfObj.now === 'function' ? Number(_perfObj.now()) : 0);\n"
        "    _perfObj.getEntries = () => _perfEntries.slice();\n"
        "    _perfObj.getEntriesByType = (t) => { const k = String(t); return _perfEntries.filter(e => e.entryType === k); };\n"
        "    _perfObj.getEntriesByName = (nm, t) => { const n = String(nm); const hasT = t !== undefined && t !== null; const k = hasT ? String(t) : ''; return _perfEntries.filter(e => e.name === n && (!hasT || e.entryType === k)); };\n"
        "    _perfObj.clearResourceTimings = () => { for (let i = _perfEntries.length - 1; i >= 0; i--) if (_perfEntries[i].entryType === 'resource') _perfEntries.splice(i, 1); };\n"
        "    _perfObj.mark = (nm, opts) => { const st = (opts && typeof opts === 'object' && opts.startTime !== undefined) ? Number(opts.startTime) : _now(); const m = new PerformanceMark(nm, st, opts && typeof opts === 'object' ? opts.detail : null); _perfEntries.push(m); return m; };\n"
        "    _perfObj.clearMarks = (nm) => { const has = nm !== undefined; const s = has ? String(nm) : ''; for (let i = _perfEntries.length - 1; i >= 0; i--) if (_perfEntries[i].entryType === 'mark' && (!has || _perfEntries[i].name === s)) _perfEntries.splice(i, 1); };\n"
        "    _perfObj.measure = (nm, stOpt, enOpt) => { const nowT = _now(); const st = (typeof stOpt === 'number') ? stOpt : 0; const en = (typeof enOpt === 'number') ? enOpt : nowT; const ms = new PerformanceMeasure(nm, st, Math.max(0, en - st), null); _perfEntries.push(ms); return ms; };\n"
        "    _perfObj.clearMeasures = (nm) => { const has = nm !== undefined; const s = has ? String(nm) : ''; for (let i = _perfEntries.length - 1; i >= 0; i--) if (_perfEntries[i].entryType === 'measure' && (!has || _perfEntries[i].name === s)) _perfEntries.splice(i, 1); };\n"
        "    globalThis._gravityRecordResourceTiming = (rawUrl, initiator) => {\n"
        "      if (!rawUrl) return;\n"
        "      let abs = String(rawUrl);\n"
        "      try { const base = (globalThis.document && globalThis.document.baseURI) || 'about:blank'; abs = new URL(abs, base).href; } catch(_) {}\n"
        "      _perfEntries.push(new PerformanceResourceTiming(abs, _now(), 0, initiator || 'other'));\n"
        "    };\n"
        "  }\n"
        "})(_gravityElProto);";
    out.append(kChunk);
    out.append(kPerfChunk);
}

/* Observable, Subscriber, Navigation API, window.postMessage */
void append_core_boot_observable_nav_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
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
        "    some(pred, opts = {}){ const inc = globalThis._gravityIncumbentWin ? globalThis._gravityIncumbentWin() : null; if(typeof pred!=='function') return Promise.reject(new TypeError()); return new Promise((resolve, reject) => { let i=0; const ctrl = new globalThis.AbortController(); const sig = (opts&&opts.signal&&globalThis.AbortSignal.any) ? globalThis.AbortSignal.any([opts.signal, ctrl.signal]) : ctrl.signal; this.subscribe({ next: v => { try{ if(pred(v, i++)){ ctrl.abort(); withInc(inc, () => resolve(true)); } }catch(e){ ctrl.abort(e); reject(e); } }, error: e => reject(e), complete: () => withInc(inc, () => resolve(false)) }, { signal: sig }); }); }\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
    out.append(kChunk1);
}

/* XMLHttpRequest */
void append_core_boot_trav_xhr_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  class XMLHttpRequest extends globalThis.EventTarget {\n"
        "    constructor(){ super(); this.readyState=0; this.status=0; this.statusText=''; this.responseType=''; this.responseText=''; this.response=''; this.responseXML=null; this.withCredentials=false; this.timeout=0; this._reqHeaders={}; this._respHeaders=''; this._aborted=false; this.onload=null; this.onerror=null; this.onabort=null; this.onloadend=null; this.onreadystatechange=null; }\n"
        "    open(m, u, async=true){\n"
        "      const rawM = String(m||'GET');\n"
        "      if (!/^[!#$%&'*+\\-.^_`|~0-9A-Za-z]+$/.test(rawM)) { throw new globalThis.DOMException('Invalid HTTP method', 'SyntaxError'); }\n"
        "      this._m=rawM.toUpperCase(); this._u=String(u||''); this._async=(async!==false); this._reqHeaders={}; this._aborted=false; this.readyState=1;\n"
        "    }\n"
        "    setRequestHeader(k, v){ if(k) this._reqHeaders[String(k)] = String(v); }\n"
        "    getAllResponseHeaders(){ return this._respHeaders || ''; }\n"
        "    getResponseHeader(k){ if(!k||!this._respHeaders) return null; const lk=String(k).toLowerCase()+':'; for(const ln of this._respHeaders.split('\\r\\n')){ if(ln.toLowerCase().startsWith(lk)) return ln.slice(lk.length).trim(); } return null; }\n"
        "    overrideMimeType(m){ this._mime=String(m); }\n"
        "    abort(){ this._aborted=true; this.readyState=0; this.status=0; const ev=new globalThis.ProgressEvent('abort'); if(typeof this.onabort==='function') this.onabort(ev); this.dispatchEvent(ev); }\n"
        "    _finishResponse(ok, status, text, url){\n"
        "      if (this._aborted) return;\n"
        "      if (ok) {\n"
        "        this.status = status || 200; this.statusText = 'OK'; this.responseText = text || '';\n"
        "        const lowU = url.split('?')[0].split('#')[0].toLowerCase();\n"
        "        const mime = this._mime || (lowU.endsWith('.xhtml')?'application/xhtml+xml':(lowU.endsWith('.xml')?'application/xml':(lowU.endsWith('.svg')?'image/svg+xml':(lowU.endsWith('.json')?'application/json':'text/html'))));\n"
        "        this._respHeaders = 'content-type: ' + mime + '\\r\\n';\n"
        "        if (this.responseType==='document'||mime==='application/xml'||mime==='application/xhtml+xml'||mime==='image/svg+xml') {\n"
        "          try{ this.responseXML = new globalThis.DOMParser().parseFromString(this.responseText, mime); }catch(_){ this.responseXML = null; }\n"
        "        }\n"
        "        if (this.responseType==='json') { try{ this.response = JSON.parse(this.responseText); }catch(_){ this.response = null; } }\n"
        "        else { this.response = (this.responseType==='document') ? this.responseXML : this.responseText; }\n"
        "        this.readyState = 4;\n"
        "        const rsEv = new globalThis.Event('readystatechange'); if(typeof this.onreadystatechange==='function') this.onreadystatechange(rsEv); this.dispatchEvent(rsEv);\n"
        "        const ldEv = new globalThis.ProgressEvent('load'); if(typeof this.onload==='function') this.onload(ldEv); this.dispatchEvent(ldEv);\n"
        "        const leEv = new globalThis.ProgressEvent('loadend'); if(typeof this.onloadend==='function') this.onloadend(leEv); this.dispatchEvent(leEv);\n"
        "      } else {\n"
        "        this.status = status || 0; this.readyState = 4;\n"
        "        const rsEv = new globalThis.Event('readystatechange'); if(typeof this.onreadystatechange==='function') this.onreadystatechange(rsEv); this.dispatchEvent(rsEv);\n"
        "        const erEv = new globalThis.ProgressEvent('error'); if(typeof this.onerror==='function') this.onerror(erEv); this.dispatchEvent(erEv);\n"
        "        const leEv = new globalThis.ProgressEvent('loadend'); if(typeof this.onloadend==='function') this.onloadend(leEv); this.dispatchEvent(leEv);\n"
        "      }\n"
        "    }\n"
        "    send(body=null){\n"
        "      let url = this._u;\n"
        "      try{ url = new URL(this._u, globalThis._gravityCurHref?globalThis._gravityCurHref():'about:blank').href; }catch(_){}\n"
        "      if (this._async && typeof globalThis.fetch === 'function') {\n"
        "        const opts = { method: this._m, headers: this._reqHeaders, credentials: this.withCredentials ? 'include' : 'same-origin' };\n"
        "        if (body !== null && body !== undefined && this._m !== 'GET' && this._m !== 'HEAD') opts.body = body;\n"
        "        globalThis.fetch(url, opts).then(r => r.text().then(t => this._finishResponse(true, r.status, t, url))).catch(() => this._finishResponse(false, 0, '', url));\n"
        "      } else {\n"
        "        const res = globalThis._gravitySyncFetch ? globalThis._gravitySyncFetch(this._m, url, body) : null;\n"
        "        this._finishResponse(!!(res && res.ok), (res && res.status) || 0, (res && res.body) || '', url);\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "  XMLHttpRequest.UNSENT=0; XMLHttpRequest.OPENED=1; XMLHttpRequest.HEADERS_RECEIVED=2; XMLHttpRequest.LOADING=3; XMLHttpRequest.DONE=4;\n"
        "  XMLHttpRequest.prototype.UNSENT=0; XMLHttpRequest.prototype.OPENED=1; XMLHttpRequest.prototype.HEADERS_RECEIVED=2; XMLHttpRequest.prototype.LOADING=3; XMLHttpRequest.prototype.DONE=4;\n"
        "  XMLHttpRequest.prototype.withCredentials = false;\n"
        "  globalThis.XMLHttpRequest = XMLHttpRequest;\n";
    out.append(kChunk);
}

namespace {

/* HTML §4.12.1.1: evaluate a dynamically inserted external <script src=...> with currentScript bound. */
JSValue js_native_eval_dynamic_script(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->destroying) return JS_UNDEFINED;
    const std::string code = js_to_std_string(ctx, argv[0]);
    if (code.empty()) return JS_UNDEFINED;
    const std::string url = (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]))
                                ? js_to_std_string(ctx, argv[1])
                                : std::string("<dynamic-script>");
    GravityDocument* doc = nullptr;
    const GravityNodeId sn =
        (argc >= 3 && JS_IsObject(argv[2])) ? resolve_doc_node(vm, argv[2], &doc) : GRAVITY_NODE_INVALID;
    if (doc != nullptr && sn != GRAVITY_NODE_INVALID) {
        const DetachedNodeKey sk = doc_node_key(doc, sn);
        if (gravity_dom_is_script_started(doc, sn) || vm->started_scripts.contains(sk)) {
            return JS_UNDEFINED;
        }
        vm->started_scripts.insert(sk);
        gravity_dom_mark_script_started(doc, sn);
    }
    if (sn != GRAVITY_NODE_INVALID) {
        vm->script_exec_stack.push_back(sn);
    }
    (void)eval_with_flags(vm, code.data(), code.size(), url.c_str(), JS_EVAL_TYPE_GLOBAL);
    if (sn != GRAVITY_NODE_INVALID && !vm->script_exec_stack.empty()) {
        vm->script_exec_stack.pop_back();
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
    std::string req_headers;
    uint8_t cred_mode = 1U; /* GRAVITY_CREDENTIALS_SAME_ORIGIN */
    if (argc >= 2 && JS_IsObject(argv[1])) {
        JSValue mv = JS_GetPropertyStr(ctx, argv[1], "method");
        if (!JS_IsUndefined(mv) && !JS_IsNull(mv)) method = js_to_std_string(ctx, mv);
        JS_FreeValue(ctx, mv);
        JSValue hv = JS_GetPropertyStr(ctx, argv[1], "headers");
        if (!JS_IsUndefined(hv) && !JS_IsNull(hv)) {
            if (JS_IsString(hv)) {
                req_headers = js_to_std_string(ctx, hv);
            } else if (JS_IsObject(hv)) {
                JSPropertyEnum* ptab = nullptr;
                uint32_t plen = 0U;
                if (JS_GetOwnPropertyNames(
                        ctx, &ptab, &plen, hv, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                    for (uint32_t hi = 0U; hi < plen; ++hi) {
                        const char* kn = JS_AtomToCString(ctx, ptab[hi].atom);
                        JSValue vv = JS_GetProperty(ctx, hv, ptab[hi].atom);
                        if (kn != nullptr) {
                            req_headers.append(kn).append(": ").append(js_to_std_string(ctx, vv)).append("\r\n");
                            JS_FreeCString(ctx, kn);
                        }
                        JS_FreeValue(ctx, vv);
                        JS_FreeAtom(ctx, ptab[hi].atom);
                    }
                    js_free(ctx, ptab);
                }
            }
        }
        JS_FreeValue(ctx, hv);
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

    auto is_rfc9110_http_token = [](std::string_view sv) noexcept -> bool {
        if (sv.empty()) return false;
        for (const char ch : sv) {
            const unsigned char u = static_cast<unsigned char>(ch);
            const bool alnum = (u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') ||
                               (u >= 'a' && u <= 'z');
            const bool tchar_punct =
                (u == '!' || u == '#' || u == '$' || u == '%' || u == '&' || u == '\'' ||
                 u == '*' || u == '+' || u == '-' || u == '.' || u == '^' || u == '_' ||
                 u == '`' || u == '|' || u == '~');
            if (!alnum && !tchar_punct) return false;
        }
        return true;
    };
    if (!is_rfc9110_http_token(method)) {
        (void)JS_ThrowTypeError(ctx, "Invalid HTTP method");
        JSValue err = JS_GetException(ctx);
        JSValue res = JS_Call(ctx, resolving[1], JS_UNDEFINED, 1, &err);
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, resolving[0]);
        JS_FreeValue(ctx, resolving[1]);
        return promise;
    }

    if (vm->host.begin_async_fetch_opts != nullptr) {
        const uint32_t f_id = vm->next_cb_id++;
        vm->pending_fetches.emplace(f_id, JsPendingFetch{resolving[0], resolving[1]});
        const GravityStatus st = vm->host.begin_async_fetch_opts(
            url_str.data(), url_str.size(), method.data(), method.size(),
            req_headers.empty() ? nullptr : req_headers.data(), req_headers.size(),
            reinterpret_cast<const uint8_t*>(req_body.data()), req_body.size(),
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

JSValue js_console_noop(JSContext*, JSValueConst, int, JSValueConst*) {
    return JS_UNDEFINED;
}

JSValue js_console_assert(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc > 0 && JS_ToBool(ctx, argv[0]) > 0) return JS_UNDEFINED;
    return (argc > 1) ? js_console_log(ctx, this_val, argc - 1, argv + 1) : JS_UNDEFINED;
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
JSValue import_meta_resolve_fn(JSContext* ctx,
                               JSValueConst,
                               int argc,
                               JSValueConst* argv,
                               int,
                               JSValueConst* func_data) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "import.meta.resolve requires a specifier");
    const std::string spec = js_to_std_string(ctx, argv[0]);
    const std::string base = js_to_std_string(ctx, func_data[0]);
    GravityUrl* b = nullptr;
    if (!base.empty() && base[0] != '<') {
        (void)gravity_url_parse(base.data(), base.size(), nullptr, nullptr, &b);
    }
    GravityUrl* res = nullptr;
    std::string out_str = spec;
    if (gravity_url_parse(spec.data(), spec.size(), b, nullptr, &res) == GRAVITY_OK && res != nullptr) {
        const GravityStrSpan href = gravity_url_href(res);
        out_str.assign(href.data, href.length);
        gravity_url_destroy(res);
    }
    gravity_url_destroy(b);
    return JS_NewStringLen(ctx, out_str.data(), out_str.size());
}

/* WHATWG HTML §8.1.6.7.2: populate import.meta.url and import.meta.resolve for every ES module. */
void set_module_import_meta(JSContext* ctx, JSModuleDef* m, const std::string& url) {
    if (ctx == nullptr || m == nullptr) return;
    JSValue meta = JS_GetImportMeta(ctx, m);
    if (JS_IsException(meta)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return;
    }
    JSValue url_val = JS_NewStringLen(ctx, url.data(), url.size());
    (void)JS_DefinePropertyValueStr(ctx, meta, "url", JS_DupValue(ctx, url_val), JS_PROP_C_W_E);
    JSValue resolve_fn = JS_NewCFunctionData2(
        ctx, &import_meta_resolve_fn, "resolve", 1, 0, 1, &url_val);
    (void)JS_DefinePropertyValueStr(ctx, meta, "resolve", resolve_fn, JS_PROP_C_W_E);
    JS_FreeValue(ctx, url_val);
    JS_FreeValue(ctx, meta);
}

char* module_normalize_fn(JSContext* ctx, const char* base, const char* name, void* opaque) {
    if (name == nullptr) return nullptr;
    auto* vm = static_cast<QuickJsVmState*>(opaque);
    GravityUrl* b = nullptr;
    if (base != nullptr && base[0] != '<') {
        (void)gravity_url_parse(base, std::strlen(base), nullptr, nullptr, &b);
    }
    if (b == nullptr && vm != nullptr && vm->host.get_page_url != nullptr) {
        const GravityStrSpan purl = vm->host.get_page_url(vm->host.host_ctx);
        if (purl.data != nullptr && purl.length > 0U) {
            (void)gravity_url_parse(purl.data, purl.length, nullptr, nullptr, &b);
        }
    }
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
        JS_ThrowReferenceError(ctx, "Failed to load module (status=%d): %s",
                               static_cast<int>(st), module_name);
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
    set_module_import_meta(ctx, m, murl);
    JS_FreeValue(ctx, func_val);
    return m;
}

void host_promise_rejection_tracker(JSContext*,
                                    JSValueConst,
                                    JSValueConst,
                                    bool,
                                    void*) {
    /* Top-level ES module rejections are captured deterministically in eval_with_flags
       after pump_microtasks(); transient rejections whose .catch() attaches later on the
       same turn (e.g. fetch(..., { signal }).catch(...)) must not pollute last_error. */
}

void register_core_classes(QuickJsVmState* vm) {
    JS_NewClassID(vm->rt, &vm->ws_class_id);
    JSClassDef ws_def{"WebSocket", &ws_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->ws_class_id, &ws_def);

    JS_NewClassID(vm->rt, &vm->wasm_class_id);
    JSClassDef wasm_def{"WasmInstance", &wasm_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->wasm_class_id, &wasm_def);
}

void register_core_bindings(QuickJsVmState* vm, JSContext* ctx, JSValue global) {
    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, &js_console_log, "log", 1));
    JS_SetPropertyStr(ctx, console_obj, "info", JS_NewCFunction(ctx, &js_console_log, "info", 1));
    JS_SetPropertyStr(ctx, console_obj, "warn", JS_NewCFunction(ctx, &js_console_log, "warn", 1));
    JS_SetPropertyStr(ctx, console_obj, "error", JS_NewCFunction(ctx, &js_console_log, "error", 1));
    JS_SetPropertyStr(ctx, console_obj, "assert", JS_NewCFunction(ctx, &js_console_assert, "assert", 1));
    static constexpr const char* kConsoleNoopMethods[] = {
        "debug", "trace", "dir", "dirxml", "table", "clear",
        "count", "countReset", "group", "groupCollapsed", "groupEnd",
        "time", "timeLog", "timeEnd", "timeStamp", "profile", "profileEnd"
    };
    for (const char* cname : kConsoleNoopMethods) {
        JS_SetPropertyStr(ctx, console_obj, cname, JS_NewCFunction(ctx, &js_console_noop, cname, 0));
    }

    JSValue perf_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, perf_obj, "now", JS_NewCFunction(ctx, &js_perf_now, "now", 0));

    JSValue wasm_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, wasm_obj, "instantiate", JS_NewCFunction(ctx, &js_wasm_instantiate, "instantiate", 1));

    JS_SetPropertyStr(ctx, global, "_gravityEvalDynamicScript", JS_NewCFunction(ctx, &js_native_eval_dynamic_script, "_gravityEvalDynamicScript", 3));
    JS_SetPropertyStr(ctx, global, "_gravityTextEncode", JS_NewCFunction(ctx, &js_text_encode, "_gravityTextEncode", 1));
    JS_SetPropertyStr(ctx, global, "_gravityTextDecode", JS_NewCFunction(ctx, &js_text_decode, "_gravityTextDecode", 2));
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
    JS_SetPropertyStr(ctx, global, "scrollTo", JS_NewCFunction(ctx, &js_scroll_to, "scrollTo", 2));
    JS_SetPropertyStr(ctx, global, "btoa", JS_NewCFunction(ctx, &js_btoa, "btoa", 1));
    JS_SetPropertyStr(ctx, global, "atob", JS_NewCFunction(ctx, &js_atob, "atob", 1));
    JS_SetPropertyStr(ctx, global, "localStorage", make_storage_obj(ctx, false));
    JS_SetPropertyStr(ctx, global, "sessionStorage", make_storage_obj(ctx, true));
    JS_SetPropertyStr(ctx, global, "WebSocket", JS_NewCFunction2(ctx, &js_ws_ctor, "WebSocket", 1, JS_CFUNC_constructor, 0));

    auto native_sync_fetch = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.fetch_url == nullptr || ac < 2) return JS_NULL;
        const std::string mth = js_to_std_string(c, av[0]);
        /* RFC 9110 §5.6.2: reject control characters / non-token bytes in JS-supplied HTTP methods
           (prevents forging internal control-byte host sentinels via _gravitySyncFetch / XHR). */
        if (mth.empty()) return JS_NULL;
        for (const char ch : mth) {
            const unsigned char u = static_cast<unsigned char>(ch);
            const bool alnum = (u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') ||
                               (u >= 'a' && u <= 'z');
            const bool tchar_punct =
                (u == '!' || u == '#' || u == '$' || u == '%' || u == '&' || u == '\'' ||
                 u == '*' || u == '+' || u == '-' || u == '.' || u == '^' || u == '_' ||
                 u == '`' || u == '|' || u == '~');
            if (!alnum && !tchar_punct) return JS_NULL;
        }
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

    JS_SetPropertyStr(ctx, global, "_gravitySyncFetch", JS_NewCFunction(ctx, native_sync_fetch, "_gravitySyncFetch", 3));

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
    auto native_set_interaction_state = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.set_interaction_state == nullptr) return JS_UNDEFINED;
        uint32_t kind = 0U;
        if (JS_ToUint32(c, &kind, av[1]) != 0) return JS_UNDEFINED;
        const bool active = JS_ToBool(c, av[2]) != 0;
        GravityNodeId nid = GRAVITY_NODE_INVALID;
        if (!JS_IsNull(av[0]) && !JS_IsUndefined(av[0])) {
            GravityDocument* idoc = nullptr;
            nid = resolve_doc_node(v, av[0], &idoc);
        }
        v->host.set_interaction_state(nid, kind, active, v->host.host_ctx);
        return JS_UNDEFINED;
    };
    auto native_has_non_passive_listener = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_FALSE;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? get_host_doc(v) : nullptr;
        if (v == nullptr || doc == nullptr) return JS_FALSE;
        size_t tlen = 0U;
        const char* tstr = JS_ToCStringLen(c, &tlen, av[1]);
        if (tstr == nullptr) return JS_FALSE;
        const std::string_view tsv(tstr, tlen);
        GravityNodeId start = GRAVITY_NODE_INVALID;
        if (!JS_IsNull(av[0]) && !JS_IsUndefined(av[0])) {
            GravityDocument* idoc = nullptr;
            start = resolve_doc_node(v, av[0], &idoc);
        }
        const GravityNodeId doc_root = gravity_document_root(doc);
        bool found = false;
        for (const auto& le : v->listeners) {
            if (le.removed || le.passive || le.type != tsv) continue;
            if (le.target == doc_root) { found = true; break; }
            for (GravityNodeId cur = start; cur != GRAVITY_NODE_INVALID;
                 cur = gravity_dom_node_parent(doc, cur)) {
                if (le.target == cur) { found = true; break; }
            }
            if (found) break;
        }
        JS_FreeCString(c, tstr);
        return found ? JS_TRUE : JS_FALSE;
    };

    JS_SetPropertyStr(ctx, global, "_gravityNodeRect", JS_NewCFunction(ctx, native_node_rect, "_gravityNodeRect", 1));
    JS_SetPropertyStr(ctx, global, "_gravityHitTest", JS_NewCFunction(ctx, native_hit_test, "_gravityHitTest", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySetInteractionState", JS_NewCFunction(ctx, native_set_interaction_state, "_gravitySetInteractionState", 3));
    JS_SetPropertyStr(ctx, global, "_gravityHasNonPassiveListener", JS_NewCFunction(ctx, native_has_non_passive_listener, "_gravityHasNonPassiveListener", 2));
    JS_SetPropertyStr(ctx, global, "_gravityViewport", JS_NewCFunction(ctx, native_viewport, "_gravityViewport", 0));
    JS_SetPropertyStr(ctx, global, "_gravitySetHooks", JS_NewCFunction(ctx, native_set_hooks, "_gravitySetHooks", 2));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryLen", JS_NewCFunction(ctx, native_hist_len, "_gravityHistoryLen", 0));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryState", JS_NewCFunction(ctx, native_hist_state, "_gravityHistoryState", 0));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryPush", JS_NewCFunction(ctx, native_hist_push, "_gravityHistoryPush", 3));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryReplace", JS_NewCFunction(ctx, native_hist_replace, "_gravityHistoryReplace", 3));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryGo", JS_NewCFunction(ctx, native_hist_go, "_gravityHistoryGo", 1));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerSpawn", JS_NewCFunction(ctx, native_worker_spawn, "_gravityWorkerSpawn", 3));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerPost", JS_NewCFunction(ctx, native_worker_post, "_gravityWorkerPost", 2));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerTerminate", JS_NewCFunction(ctx, native_worker_term, "_gravityWorkerTerminate", 1));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerSelfPost", JS_NewCFunction(ctx, native_worker_self_post, "_gravityWorkerSelfPost", 1));
    JS_SetPropertyStr(ctx, global, "_gravityIsWorkerCtx", JS_NewBool(ctx, vm->host.worker_post_to_parent != nullptr));
}

void setup_dom_globals(QuickJsVmState* vm) {
    JSContext* ctx = vm->ctx;
    register_dom_classes(vm);
    register_html_media_canvas_classes(vm);
    register_svg_url_classes(vm);
    register_core_classes(vm);

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue el_proto = JS_UNDEFINED;
    register_dom_bindings(vm, ctx, global, &el_proto);
    register_html_forms_bindings(vm, ctx, global, el_proto);
    register_html_media_canvas_bindings(vm, ctx, global, el_proto);
    JS_FreeValue(ctx, el_proto);
    register_cssom_bindings(vm, ctx, global);
    register_svg_url_bindings(vm, ctx, global);
    register_core_bindings(vm, ctx, global);
    JS_FreeValue(ctx, global);

    std::string boot_js;
    append_cssom_boot_computed_style_js(boot_js);
    append_core_boot_domexc_blob_js(boot_js);
    append_svg_url_boot_blob_url_js(boot_js);
    append_cssom_boot_inline_style_proxy_js(boot_js);
    append_dom_boot_dataset_events_html_js(boot_js);
    append_svg_url_boot_usp_iter_js(boot_js);
    append_cssom_boot_match_media_js(boot_js);
    append_dom_boot_collections_doc_mixin_js(boot_js);
    eval_boot_script(vm, boot_js, "<gravity-boot>");

    std::string boot_p24;
    append_core_boot_p24_abort_headers_js(boot_p24);
    append_html_forms_boot_formdata_js(boot_p24);
    append_core_boot_p24_fetch_js(boot_p24);
    append_dom_boot_p24_nodes_js(boot_p24);
    append_html_media_canvas_boot_media_js(boot_p24);
    append_dom_boot_p24_html_ifaces_js(boot_p24);
    append_html_media_canvas_boot_img_iframe_src_js(boot_p24);
    append_svg_url_boot_svg_core_js(boot_p24);
    append_core_boot_p24_date_locale_js(boot_p24);
    append_svg_url_boot_svg_geom_js(boot_p24);
    append_html_media_canvas_boot_img_decode_js(boot_p24);
    append_svg_url_boot_svg_smil_viewbox_js(boot_p24);
    append_html_media_canvas_boot_image_canvas_js(boot_p24);
    append_dom_boot_p24_selection_highlights_js(boot_p24);
    append_cssom_boot_p24_css_namespace_js(boot_p24);
    append_dom_boot_p24_nodefilter_js(boot_p24);
    append_core_boot_p24_location_history_js(boot_p24);
    append_html_media_canvas_boot_iframe_realm_js(boot_p24);
    append_core_boot_p24_workers_observers_js(boot_p24);
    eval_boot_script(vm, boot_p24, "<gravity-phase24-boot>");

    std::string boot_obs;
    append_core_boot_observable_nav_js(boot_obs);
    eval_boot_script(vm, boot_obs, "<gravity-observable-nav-boot>");

    std::string boot_extras;
    append_dom_boot_extras_attr_range_js(boot_extras);
    append_cssom_boot_extras_rules_sheets_js(boot_extras);
    append_dom_boot_extras_domimpl_events_js(boot_extras);
    append_cssom_boot_extras_fontface_js(boot_extras);
    append_dom_boot_extras_doc_ids_js(boot_extras);
    eval_boot_script(vm, boot_extras, "<gravity-boot-extras>");

    std::string boot_trav;
    append_dom_boot_trav_node_pi_js(boot_trav);
    append_core_boot_trav_xhr_js(boot_trav);
    append_dom_boot_trav_shadow_ce_js(boot_trav);
    append_svg_url_boot_link_url_props_js(boot_trav);
    append_cssom_boot_trav_anim_interp_js(boot_trav);
    append_dom_boot_trav_walker_ni_eh_js(boot_trav);
    append_html_media_canvas_boot_canvas_dims_js(boot_trav);
    append_dom_boot_trav_slot_link_meta_js(boot_trav);
    append_html_media_canvas_boot_iframe_attrs_js(boot_trav);
    append_dom_boot_trav_dialog_script_js(boot_trav);
    append_html_forms_boot_select_option_js(boot_trav);
    append_dom_boot_trav_user_fs_pointer_js(boot_trav);
    append_html_forms_boot_form_input_js(boot_trav);
    append_dom_boot_trav_scroll_focus_xpath_js(boot_trav);
    eval_boot_script(vm, boot_trav, "<gravity-boot-traversal>");

    install_dom_post_boot(vm);
    install_cssom_post_boot(vm);
    install_svg_url_post_boot(vm);
    install_html_forms_post_boot(vm);
    install_html_media_canvas_post_boot(vm);

    /* RFC 9110 §14.2: wrap _gravityProbeMedia with a per-VM memoized, bounded byte-range probe
       so media container sniffing inspects the container header without downloading multi-MB streams
       or repeating probes for the same URL. Delegates data: URIs directly to the original sniffer. */
    {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue orig_probe = JS_GetPropertyStr(ctx, g, "_gravityProbeMedia");
        if (JS_IsFunction(ctx, orig_probe)) {
            JSValue map_ctor = JS_GetPropertyStr(ctx, g, "Map");
            JSValue probe_cache = JS_IsFunction(ctx, map_ctor)
                                      ? JS_CallConstructor(ctx, map_ctor, 0, nullptr)
                                      : JS_UNDEFINED;
            JS_FreeValue(ctx, map_ctor);
            auto native_probe_media_bounded = [](JSContext* c, JSValueConst, int ac,
                                                 JSValueConst* av, int, JSValue* fn_data) -> JSValue {
                constexpr size_t kDataIdxOrigProbe = 0U;
                constexpr size_t kDataIdxCacheMap = 1U;
                constexpr size_t kDataIdxPreloadCheck = 2U;
                constexpr std::string_view kSchemeData = "data:";
                constexpr std::string_view kSchemeHttp = "http://";
                constexpr std::string_view kSchemeHttps = "https://";
                auto ascii_starts_with_ci = [](std::string_view s, std::string_view pfx) noexcept -> bool {
                    if (s.size() < pfx.size()) return false;
                    for (size_t i = 0U; i < pfx.size(); ++i) {
                        char a = s[i];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
                        if (a != pfx[i]) return false;
                    }
                    return true;
                };
                auto drain_js_exc = [](JSContext* ec, JSValue val) noexcept -> bool {
                    if (!JS_IsException(val)) return false;
                    JSValue exc = JS_GetException(ec);
                    JS_FreeValue(ec, exc);
                    return true;
                };
                if (ac < 1) return JS_FALSE;
                const std::string url = js_to_std_string(c, av[0]);
                if (url.empty()) return JS_FALSE;
                if (ascii_starts_with_ci(url, kSchemeData)) {
                    return JS_Call(c, fn_data[kDataIdxOrigProbe], JS_UNDEFINED, 1, av);
                }
                /* HTML §4.8.11.5 step 2: when every media element referencing this URL has
                   preload="none", no autoplay, and is paused, suspend without a network request
                   (uncached so an explicit play() or preload change performs a real probe). */
                if (ascii_starts_with_ci(url, kSchemeHttp) || ascii_starts_with_ci(url, kSchemeHttps)) {
                    JSValue check_fn = fn_data[kDataIdxPreloadCheck];
                    if (JS_IsFunction(c, check_fn)) {
                        JSValue skip_v = JS_Call(c, check_fn, JS_UNDEFINED, 1, av);
                        const bool threw = drain_js_exc(c, skip_v);
                        const bool should_defer = (!threw && JS_ToBool(c, skip_v) > 0);
                        JS_FreeValue(c, skip_v);
                        if (should_defer) return JS_TRUE;
                    }
                }
                JSValue cache_map = fn_data[kDataIdxCacheMap];
                if (JS_IsObject(cache_map)) {
                    JSValue has_fn = JS_GetPropertyStr(c, cache_map, "has");
                    if (JS_IsFunction(c, has_fn)) {
                        JSValue has_res = JS_Call(c, has_fn, cache_map, 1, av);
                        const bool has_threw = drain_js_exc(c, has_res);
                        const bool hit = (!has_threw && JS_ToBool(c, has_res) > 0);
                        JS_FreeValue(c, has_res);
                        JS_FreeValue(c, has_fn);
                        if (hit) {
                            JSValue get_fn = JS_GetPropertyStr(c, cache_map, "get");
                            JSValue cached = JS_IsFunction(c, get_fn)
                                                 ? JS_Call(c, get_fn, cache_map, 1, av)
                                                 : JS_FALSE;
                            JS_FreeValue(c, get_fn);
                            if (drain_js_exc(c, cached)) {
                                JS_FreeValue(c, cached);
                                return JS_FALSE;
                            }
                            return cached;
                        }
                    } else {
                        JS_FreeValue(c, has_fn);
                    }
                }
                QuickJsVmState* v = vm_from_ctx(c);
                bool ok = true;
                if (v != nullptr && v->host.fetch_url != nullptr) {
                    /* Control-byte internal sentinel (illegal RFC 9110 token, unforgeable from JS). */
                    constexpr std::string_view kProbeMethod = "\x1F" "MEDIA-SNIFF";
                    constexpr size_t kMinSniffBytes = 4U;
                    constexpr size_t kIsoBmffMin = 12U;
                    constexpr size_t kIsoBmffOff = 4U;
                    constexpr size_t kRiffMin = 12U;
                    constexpr size_t kRiffFourCcOff = 8U;
                    constexpr size_t kFourCc = 4U;
                    constexpr size_t kId3Len = 3U;
                    constexpr uint8_t kMpegSync0 = 0xFFU;
                    constexpr uint8_t kMpegSyncMask1 = 0xE0U;
                    static constexpr uint8_t kEbmlSig[kFourCc] = {0x1AU, 0x45U, 0xDFU, 0xA3U};
                    static constexpr std::string_view kStubMagic = "GRAVITY_MEDIA";
                    uint16_t status = 0U;
                    GravityOwnedBuffer buf{};
                    const GravityAllocator* alloc = (v->adapter != nullptr) ? v->adapter->allocator : nullptr;
                    const GravityStatus st = v->host.fetch_url(
                        url.data(), url.size(), kProbeMethod.data(), kProbeMethod.size(),
                        nullptr, 0U, &status, alloc, &buf, v->host.host_ctx);
                    ok = false;
                    if (st == GRAVITY_OK && status >= kHttpOkMin && status <= kHttpOkMax &&
                        buf.data != nullptr && buf.length >= kMinSniffBytes) {
                        const uint8_t* d = buf.data;
                        const size_t n = buf.length;
                        if ((n == kStubMagic.size() && std::memcmp(d, kStubMagic.data(), kStubMagic.size()) == 0) ||
                            (n >= kIsoBmffMin && std::memcmp(d + kIsoBmffOff, "ftyp", kFourCc) == 0) ||
                            std::memcmp(d, kEbmlSig, kFourCc) == 0 ||
                            std::memcmp(d, "OggS", kFourCc) == 0 ||
                            (n >= kRiffMin && std::memcmp(d, "RIFF", kFourCc) == 0 &&
                             (std::memcmp(d + kRiffFourCcOff, "WAVE", kFourCc) == 0 ||
                              std::memcmp(d + kRiffFourCcOff, "AVI ", kFourCc) == 0)) ||
                            std::memcmp(d, "fLaC", kFourCc) == 0 ||
                            std::memcmp(d, "ID3", kId3Len) == 0 ||
                            (d[0] == kMpegSync0 && (d[1] & kMpegSyncMask1) == kMpegSyncMask1)) {
                            ok = true;
                        }
                    }
                    gravity_owned_buffer_free(&buf);
                }
                JSValue res = JS_NewBool(c, ok);
                if (JS_IsObject(cache_map)) {
                    JSValue set_fn = JS_GetPropertyStr(c, cache_map, "set");
                    if (JS_IsFunction(c, set_fn)) {
                        constexpr int kMapSetArgCount = 2;
                        JSValueConst sargs[kMapSetArgCount] = {av[0], res};
                        JSValue sr = JS_Call(c, set_fn, cache_map, kMapSetArgCount, const_cast<JSValue*>(sargs));
                        (void)drain_js_exc(c, sr);
                        JS_FreeValue(c, sr);
                    }
                    JS_FreeValue(c, set_fn);
                }
                return res;
            };
            static constexpr std::string_view kPreloadNoneCheckJs =
                "(function(targetUrl){\n"
                "  if (!globalThis.document || !globalThis.document.querySelectorAll) return false;\n"
                "  const media = globalThis.document.querySelectorAll('video, audio');\n"
                "  if (!media || !media.length) return false;\n"
                "  const base = globalThis.document.baseURI || (globalThis.location && globalThis.location.href) || undefined;\n"
                "  let matched = false;\n"
                "  for (let i = 0; i < media.length; i++) {\n"
                "    const m = media[i];\n"
                "    let hits = (m.currentSrc === targetUrl);\n"
                "    if (!hits) {\n"
                "      const s = m.getAttribute('src');\n"
                "      if (s) { try { if (new globalThis.URL(s, base).href === targetUrl) hits = true; } catch(_) {} }\n"
                "    }\n"
                "    if (!hits) {\n"
                "      for (let ch = m.firstChild; ch; ch = ch.nextSibling) {\n"
                "        if (ch.nodeType === 1 && ch.localName === 'source') {\n"
                "          const ss = ch.getAttribute('src');\n"
                "          if (ss) { try { if (new globalThis.URL(ss, base).href === targetUrl) { hits = true; break; } } catch(_) {} }\n"
                "        }\n"
                "      }\n"
                "    }\n"
                "    if (!hits) continue;\n"
                "    matched = true;\n"
                "    const pl = (m.getAttribute('preload') || '').toLowerCase();\n"
                "    if (pl !== 'none' || m.hasAttribute('autoplay') || !m.paused) return false;\n"
                "  }\n"
                "  return matched;\n"
                "})";
            JSValue preload_none_check = JS_Eval(
                ctx, kPreloadNoneCheckJs.data(), kPreloadNoneCheckJs.size(),
                "<gravity-media-preload-check>", JS_EVAL_TYPE_GLOBAL);
            constexpr int kProbeDataCount = 3;
            JSValueConst fdata[kProbeDataCount] = {orig_probe, probe_cache, preload_none_check};
            JSValue wrapped = JS_NewCFunctionData(
                ctx, native_probe_media_bounded, 1, 0, kProbeDataCount, const_cast<JSValue*>(fdata));
            JS_SetPropertyStr(ctx, g, "_gravityProbeMedia", wrapped);
            JS_FreeValue(ctx, preload_none_check);
            JS_FreeValue(ctx, probe_cache);
        }
        JS_FreeValue(ctx, orig_probe);
        JS_FreeValue(ctx, g);
    }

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


} /* namespace */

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
    const bool is_module = ((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE);
    std::string filename_str;
    if (source_url != nullptr && source_url[0] != '\0') {
        filename_str = source_url;
    } else if (is_module && vm->host.get_page_url != nullptr) {
        const GravityStrSpan purl = vm->host.get_page_url(vm->host.host_ctx);
        filename_str = (purl.data != nullptr && purl.length > 0U)
                           ? std::string(purl.data, purl.length)
                           : std::string("<inline>");
    } else {
        filename_str = "<inline>";
    }
    GravityStatus st = GRAVITY_OK;
    if (is_module) {
        JSValue func_val = JS_Eval(vm->ctx, src.data(), src.size(), filename_str.c_str(),
                                   eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(func_val)) {
            record_js_exception(vm);
            return GRAVITY_ERR_SYNTAX;
        }
        auto* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val));
        set_module_import_meta(vm->ctx, m, filename_str);
        JSValue val = JS_EvalFunction(vm->ctx, func_val);
        if (JS_IsException(val)) {
            record_js_exception(vm);
            st = GRAVITY_ERR_SYNTAX;
        } else {
            pump_microtasks(vm);
            if (JS_IsPromise(val) && JS_PromiseState(vm->ctx, val) == JS_PROMISE_REJECTED) {
                JSValue reason = JS_PromiseResult(vm->ctx, val);
                JS_PromiseMarkAsHandled(vm->ctx, val);
                record_js_error_value(vm, reason);
                JS_FreeValue(vm->ctx, reason);
                st = GRAVITY_ERR_SYNTAX;
            }
        }
        JS_FreeValue(vm->ctx, val);
        return st;
    }
    JSValue val = JS_Eval(vm->ctx, src.data(), src.size(), filename_str.c_str(), eval_flags);
    if (JS_IsException(val)) {
        record_js_exception(vm);
        st = GRAVITY_ERR_SYNTAX;
    }
    JS_FreeValue(vm->ctx, val);
    pump_microtasks(vm);
    return st;
}

void invalidate_dom_query_caches() noexcept;

namespace {

/* ======================== GravityScriptRuntimePort Thunks ======================== */

void* port_create_vm(const GravityScriptHostCallbacks* host, void* port_ctx) {
    invalidate_dom_query_caches();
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
    JS_SetHostPromiseRejectionTracker(vm->rt, &host_promise_rejection_tracker, vm);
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
    invalidate_dom_query_caches();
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
    ScopedEvalBudget budget(vm);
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
    if (ev_sv == "load" && target != GRAVITY_NODE_INVALID && get_host_doc(vm) != nullptr &&
        target != gravity_document_root(get_host_doc(vm))) {
        JSContext* ctx = vm->ctx;
        JSValue glob = JS_GetGlobalObject(ctx);
        JSValue el = make_element_js(ctx, target);
        if (JS_IsObject(el)) {
            /* W3C Resource Timing Level 2: record host-loaded resource URL before 'load' fires. */
            const GravityDocument* hdoc = get_host_doc(vm);
            if (hdoc != nullptr && gravity_dom_node_kind(hdoc, target) == GRAVITY_NODE_ELEMENT) {
                const GravityAtom ttag = gravity_dom_node_local_name(hdoc, target);
                const char* url_prop = nullptr;
                const char* init_type = nullptr;
                if (ttag == GRAVITY_ATOM_LINK) { url_prop = "href"; init_type = "link"; }
                else if (ttag == GRAVITY_ATOM_SCRIPT) { url_prop = "src"; init_type = "script"; }
                else if (ttag == GRAVITY_ATOM_IMG) { url_prop = "src"; init_type = "img"; }
                else if (ttag == GRAVITY_ATOM_IFRAME) { url_prop = "src"; init_type = "iframe"; }
                if (url_prop != nullptr) {
                    JSValue uv = JS_GetPropertyStr(ctx, el, url_prop);
                    if (JS_IsString(uv)) {
                        const std::string res_url = js_to_std_string(ctx, uv);
                        if (!res_url.empty()) {
                            JSValue prev_rec = JS_GetPropertyStr(ctx, el, "_gravityPerfRecorded");
                            const std::string prev_s = JS_IsString(prev_rec) ? js_to_std_string(ctx, prev_rec) : std::string{};
                            JS_FreeValue(ctx, prev_rec);
                            if (prev_s != res_url) {
                                JS_SetPropertyStr(ctx, el, "_gravityPerfRecorded",
                                                  JS_NewStringLen(ctx, res_url.data(), res_url.size()));
                                if (ttag == GRAVITY_ATOM_LINK) {
                                    JS_SetPropertyStr(ctx, el, "_gravityLinkLoadedHref",
                                                      JS_NewStringLen(ctx, res_url.data(), res_url.size()));
                                }
                                JSValue rfn = JS_GetPropertyStr(ctx, glob, "_gravityRecordResourceTiming");
                                if (JS_IsFunction(ctx, rfn)) {
                                    JSValueConst rargs[2] = {
                                        JS_NewStringLen(ctx, res_url.data(), res_url.size()),
                                        JS_NewString(ctx, init_type)};
                                    JSValue rr = JS_Call(ctx, rfn, glob, 2, const_cast<JSValue*>(rargs));
                                    JS_FreeValue(ctx, rr);
                                    JS_FreeValue(ctx, const_cast<JSValue&>(rargs[0]));
                                    JS_FreeValue(ctx, const_cast<JSValue&>(rargs[1]));
                                }
                                JS_FreeValue(ctx, rfn);
                            }
                        }
                    }
                    JS_FreeValue(ctx, uv);
                }
            }
            JSValue ctor = JS_GetPropertyStr(ctx, glob, "Event");
            if (JS_IsFunction(ctx, ctor)) {
                JSValue init_obj = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, init_obj, "bubbles", JS_FALSE);
                JS_SetPropertyStr(ctx, init_obj, "cancelable", JS_FALSE);
                JSValueConst cargs[2] = {JS_NewString(ctx, event_name), init_obj};
                JSValue ev = JS_CallConstructor(ctx, ctor, 2, const_cast<JSValue*>(cargs));
                JS_FreeValue(ctx, const_cast<JSValue&>(cargs[0]));
                JS_FreeValue(ctx, init_obj);
                if (JS_IsObject(ev)) {
                    (void)JS_DefinePropertyValueStr(ctx, ev, "isTrusted", JS_TRUE, JS_PROP_ENUMERABLE);
                    JSValue de = JS_GetPropertyStr(ctx, el, "dispatchEvent");
                    if (JS_IsFunction(ctx, de)) {
                        JSValue dr = JS_Call(ctx, de, el, 1, &ev);
                        if (JS_IsException(dr)) record_js_exception(vm);
                        JS_FreeValue(ctx, dr);
                    }
                    JS_FreeValue(ctx, de);
                    JSValue onl = JS_GetPropertyStr(ctx, el, "onload");
                    if (JS_IsFunction(ctx, onl)) {
                        JSValue r = JS_Call(ctx, onl, el, 1, &ev);
                        if (JS_IsException(r)) record_js_exception(vm);
                        JS_FreeValue(ctx, r);
                    } else {
                        JSValue ga = JS_GetPropertyStr(ctx, el, "getAttribute");
                        if (JS_IsFunction(ctx, ga)) {
                            JSValue k = JS_NewString(ctx, "onload");
                            JSValue av = JS_Call(ctx, ga, el, 1, &k);
                            JS_FreeValue(ctx, k);
                            if (JS_IsString(av)) {
                                const char* cs = JS_ToCString(ctx, av);
                                if (cs != nullptr && cs[0] != '\0') {
                                    const std::string code = std::string("(function(event){") + cs + "})";
                                    JSValue fn = JS_Eval(ctx, code.c_str(), code.size(), "<onload>", JS_EVAL_TYPE_GLOBAL);
                                    if (JS_IsFunction(ctx, fn)) {
                                        JSValue r = JS_Call(ctx, fn, el, 1, &ev);
                                        if (JS_IsException(r)) record_js_exception(vm);
                                        JS_FreeValue(ctx, r);
                                    } else if (JS_IsException(fn)) {
                                        record_js_exception(vm);
                                    }
                                    JS_FreeValue(ctx, fn);
                                }
                                if (cs != nullptr) JS_FreeCString(ctx, cs);
                            }
                            JS_FreeValue(ctx, av);
                        }
                        JS_FreeValue(ctx, ga);
                    }
                    JS_FreeValue(ctx, onl);
                }
                JS_FreeValue(ctx, ev);
            }
            JS_FreeValue(ctx, ctor);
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
        /* HTML §8.1.8.1: ensure content-attribute handlers (e.g. <body onload> parsed after <head><script>) are bound before 'load'. */
        if (ev_sv == "load") {
            const GravityDocument* hdoc = get_host_doc(vm);
            if (hdoc != nullptr) {
                const size_t ncnt = gravity_document_node_count(hdoc);
                if (ncnt != vm->last_synced_node_count) {
                    vm->last_synced_node_count = ncnt;
                    JSValue sfn = JS_GetPropertyStr(ctx, glob, "_gravitySyncIds");
                    if (JS_IsFunction(ctx, sfn)) {
                        JSValue sr = JS_Call(ctx, sfn, glob, 0, nullptr);
                        JS_FreeValue(ctx, sr);
                    }
                    JS_FreeValue(ctx, sfn);
                }
            }
        }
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
            JS_SetPropertyStr(ctx, ev_obj, "_dispatching", JS_TRUE);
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
            JS_SetPropertyStr(ctx, ev_obj, "_dispatching", JS_FALSE);
            JS_SetPropertyStr(ctx, ev_obj, "currentTarget", JS_NULL);
            JS_SetPropertyStr(ctx, ev_obj, "eventPhase", JS_NewInt32(ctx, 0));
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
    ScopedEvalBudget budget(vm);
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
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying) return;
    ScopedEvalBudget budget(vm);
    pump_microtasks(vm);
}

void port_notify_layout_observers(void* raw_vm, void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying || vm->in_notify_observers ||
        !JS_IsFunction(vm->ctx, vm->notify_observers_fn)) {
        return;
    }
    struct NotifyGuard {
        bool& flag;
        explicit NotifyGuard(bool& f) noexcept : flag(f) { flag = true; }
        ~NotifyGuard() { flag = false; }
    } nguard(vm->in_notify_observers);
    ScopedEvalBudget budget(vm);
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
    ScopedEvalBudget budget(vm);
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


void port_upgrade_custom_element(void* raw_vm,
                                 GravityDocument* doc,
                                 GravityNodeId node,
                                 void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID) return;
    ScopedEvalBudget budget(vm);
    upgrade_node_if_custom(vm, doc, node);
}

} /* namespace */

} /* namespace gravity::qjs */

extern "C" {

using namespace gravity::qjs;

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

