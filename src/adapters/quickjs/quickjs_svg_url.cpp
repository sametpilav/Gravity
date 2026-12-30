#include "quickjs_internal.hpp"

namespace gravity::qjs {

namespace {

constexpr uint16_t kUrlOriginDefaultPortNone = GRAVITY_URL_DEFAULT_PORT_NONE;
constexpr uint16_t kUrlOriginHttpPort = GRAVITY_URL_HTTP_PORT;
constexpr uint16_t kUrlOriginHttpsPort = GRAVITY_URL_HTTPS_PORT;
constexpr uint16_t kUrlOriginFtpPort = GRAVITY_URL_FTP_PORT;
constexpr uint32_t kUrlSearchPairArity = 2U;
constexpr size_t kUrlMaxIterEntries = 65536U;

/* WebIDL §3.2.15 USVString conversion: replaces lone UTF-16 surrogates with U+FFFD
   and propagates JS ToString exceptions cleanly. */
bool js_to_usv_string(JSContext* ctx, JSValueConst val, std::string* out) {
    if (out == nullptr) return false;
    out->clear();
    size_t len = 0U;
    const uint16_t* u16 = JS_ToCStringLenUTF16(ctx, &len, val);
    if (u16 == nullptr) return false;
    const std::u16string tmp(reinterpret_cast<const char16_t*>(u16), len);
    JS_FreeCStringUTF16(ctx, u16);
    *out = u16_to_utf8_lossy(tmp);
    return true;
}

uint16_t default_port_for_origin_scheme(std::string_view scheme) noexcept {
    if (scheme == "http" || scheme == "ws") return kUrlOriginHttpPort;
    if (scheme == "https" || scheme == "wss") return kUrlOriginHttpsPort;
    if (scheme == "ftp") return kUrlOriginFtpPort;
    return kUrlOriginDefaultPortNone;
}

void url_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsUrlWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) { gravity_url_destroy(w->url); delete w; }
}

void params_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsParamsWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) {
        if (w->owned && w->params != nullptr) gravity_url_search_params_destroy(w->params);
        delete w;
    }
}

JsUrlWrap* require_url_wrap(JSContext* ctx, JSValueConst tv) {
    auto* vm = vm_from_ctx(ctx);
    if (vm == nullptr) {
        (void)JS_ThrowTypeError(ctx, "Illegal invocation");
        return nullptr;
    }
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) {
        (void)JS_ThrowTypeError(ctx, "Illegal invocation");
        return nullptr;
    }
    return uw;
}

JsParamsWrap* require_params_wrap(JSContext* ctx, JSValueConst tv) {
    auto* vm = vm_from_ctx(ctx);
    if (vm == nullptr) {
        (void)JS_ThrowTypeError(ctx, "Illegal invocation");
        return nullptr;
    }
    auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm->params_class_id));
    if (pw == nullptr || pw->params == nullptr) {
        (void)JS_ThrowTypeError(ctx, "Illegal invocation");
        return nullptr;
    }
    return pw;
}

JSValue js_params_get(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_ThrowTypeError(c, "URLSearchParams.get requires 1 argument");
    std::string nm;
    if (!js_to_usv_string(c, av[0], &nm)) return JS_EXCEPTION;
    GravityStrSpan sp{};
    if (!gravity_url_search_params_get(pw->params, nm.data(), nm.size(), &sp)) return JS_NULL;
    return JS_NewStringLen(c, sp.data ? sp.data : "", sp.length);
}

JSValue js_params_get_all(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_ThrowTypeError(c, "URLSearchParams.getAll requires 1 argument");
    std::string nm;
    if (!js_to_usv_string(c, av[0], &nm)) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(c);
    GravityStrSpan* vals = nullptr;
    size_t cnt = 0U;
    if (gravity_url_search_params_get_all(
            pw->params, nm.data(), nm.size(), nullptr, &vals, &cnt) == GRAVITY_OK) {
        for (size_t i = 0U; i < cnt; ++i) {
            JS_SetPropertyUint32(
                c, arr, static_cast<uint32_t>(i),
                JS_NewStringLen(c, vals[i].data ? vals[i].data : "", vals[i].length));
        }
        gravity_url_search_params_free_values(nullptr, vals, cnt);
    }
    return arr;
}

JSValue js_params_has(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_ThrowTypeError(c, "URLSearchParams.has requires 1 argument");
    std::string nm;
    if (!js_to_usv_string(c, av[0], &nm)) return JS_EXCEPTION;
    if (ac >= 2 && !JS_IsUndefined(av[1])) {
        std::string val;
        if (!js_to_usv_string(c, av[1], &val)) return JS_EXCEPTION;
        return JS_NewBool(
            c, gravity_url_search_params_has_value(
                   pw->params, nm.data(), nm.size(), val.data(), val.size()));
    }
    return JS_NewBool(c, gravity_url_search_params_has(pw->params, nm.data(), nm.size()));
}

JSValue js_params_set(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 2) return JS_ThrowTypeError(c, "URLSearchParams.set requires 2 arguments");
    std::string nm;
    std::string val;
    if (!js_to_usv_string(c, av[0], &nm)) return JS_EXCEPTION;
    if (!js_to_usv_string(c, av[1], &val)) return JS_EXCEPTION;
    (void)gravity_url_search_params_set(pw->params, nm.data(), nm.size(), val.data(), val.size());
    return JS_UNDEFINED;
}

JSValue js_params_append(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 2) return JS_ThrowTypeError(c, "URLSearchParams.append requires 2 arguments");
    std::string nm;
    std::string val;
    if (!js_to_usv_string(c, av[0], &nm)) return JS_EXCEPTION;
    if (!js_to_usv_string(c, av[1], &val)) return JS_EXCEPTION;
    (void)gravity_url_search_params_append(pw->params, nm.data(), nm.size(), val.data(), val.size());
    return JS_UNDEFINED;
}

JSValue js_params_delete(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_ThrowTypeError(c, "URLSearchParams.delete requires 1 argument");
    std::string nm;
    if (!js_to_usv_string(c, av[0], &nm)) return JS_EXCEPTION;
    if (ac >= 2 && !JS_IsUndefined(av[1])) {
        std::string val;
        if (!js_to_usv_string(c, av[1], &val)) return JS_EXCEPTION;
        gravity_url_search_params_delete_value(
            pw->params, nm.data(), nm.size(), val.data(), val.size());
    } else {
        gravity_url_search_params_delete(pw->params, nm.data(), nm.size());
    }
    return JS_UNDEFINED;
}

JSValue js_params_sort(JSContext* c, JSValueConst tv, int, JSValueConst*) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    (void)gravity_url_search_params_sort(pw->params);
    return JS_UNDEFINED;
}

JSValue js_params_to_string(JSContext* c, JSValueConst tv, int, JSValueConst*) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    GravityOwnedBuffer ob{};
    (void)gravity_url_search_params_to_string(pw->params, nullptr, &ob);
    JSValue r = JS_NewStringLen(
        c, ob.data ? reinterpret_cast<const char*>(ob.data) : "", ob.length);
    gravity_owned_buffer_free(&ob);
    return r;
}

JSValue js_params_entry_at(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    uint32_t idx = 0U;
    if (JS_ToUint32(c, &idx, av[0]) != 0) return JS_EXCEPTION;
    const size_t n = gravity_url_search_params_count(pw->params);
    if (static_cast<size_t>(idx) >= n) return JS_UNDEFINED;
    const GravityStrSpan ks = gravity_url_search_params_name_at(pw->params, idx);
    const GravityStrSpan vs = gravity_url_search_params_value_at(pw->params, idx);
    JSValue pair = JS_NewArray(c);
    JS_SetPropertyUint32(c, pair, 0U, JS_NewStringLen(c, ks.data ? ks.data : "", ks.length));
    JS_SetPropertyUint32(c, pair, 1U, JS_NewStringLen(c, vs.data ? vs.data : "", vs.length));
    return pair;
}

JSValue js_params_entries_arr(JSContext* c, JSValueConst tv, int, JSValueConst*) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(c);
    const size_t n = gravity_url_search_params_count(pw->params);
    for (size_t i = 0U; i < n; ++i) {
        const GravityStrSpan ks = gravity_url_search_params_name_at(pw->params, i);
        const GravityStrSpan vs = gravity_url_search_params_value_at(pw->params, i);
        JSValue pair = JS_NewArray(c);
        JS_SetPropertyUint32(c, pair, 0U, JS_NewStringLen(c, ks.data ? ks.data : "", ks.length));
        JS_SetPropertyUint32(c, pair, 1U, JS_NewStringLen(c, vs.data ? vs.data : "", vs.length));
        JS_SetPropertyUint32(c, arr, static_cast<uint32_t>(i), pair);
    }
    return arr;
}

JSValue js_params_get_size(JSContext* c, JSValueConst tv, int, JSValueConst*) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    return JS_NewUint32(c, static_cast<uint32_t>(gravity_url_search_params_count(pw->params)));
}

JSValue js_params_foreach(JSContext* c, JSValueConst tv, int ac, JSValueConst* av) {
    auto* pw = require_params_wrap(c, tv);
    if (pw == nullptr) return JS_EXCEPTION;
    if (ac < 1 || !JS_IsFunction(c, av[0])) {
        return JS_ThrowTypeError(c, "URLSearchParams.forEach callback must be a function");
    }
    JSValueConst this_arg = (ac >= 2) ? av[1] : JS_UNDEFINED;
    constexpr int kForEachCallbackArgCount = 3;
    for (size_t i = 0U; i < gravity_url_search_params_count(pw->params); ++i) {
        const GravityStrSpan ks = gravity_url_search_params_name_at(pw->params, i);
        const GravityStrSpan vs = gravity_url_search_params_value_at(pw->params, i);
        JSValue args[kForEachCallbackArgCount] = {
            JS_NewStringLen(c, vs.data ? vs.data : "", vs.length),
            JS_NewStringLen(c, ks.data ? ks.data : "", ks.length),
            JS_DupValue(c, tv)};
        JSValue r = JS_Call(c, av[0], this_arg, kForEachCallbackArgCount, args);
        for (int k = 0; k < kForEachCallbackArgCount; ++k) JS_FreeValue(c, args[k]);
        if (JS_IsException(r)) return r;
        JS_FreeValue(c, r);
    }
    return JS_UNDEFINED;
}

JSValue make_url_search_params_js(JSContext* ctx,
                                  QuickJsVmState* vm,
                                  GravityUrlSearchParams* p,
                                  bool owned,
                                  JSValueConst owner_url) {
    if (p == nullptr) return JS_ThrowTypeError(ctx, "OOM");
    JSValue obj = JS_NewObjectClass(ctx, vm->params_class_id);
    if (JS_IsException(obj)) {
        if (owned) gravity_url_search_params_destroy(p);
        return obj;
    }
    JS_SetOpaque(obj, new JsParamsWrap{p, owned});
    if (!JS_IsUndefined(owner_url)) {
        /* Pin parent URL object so live_params cannot dangle across GC cycles. */
        (void)JS_DefinePropertyValueStr(
            ctx, obj, "_gravityOwnerUrl", JS_DupValue(ctx, owner_url), 0);
    }
    return obj;
}

JSValue js_url_to_string(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, this_val);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_href(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}

JSValue js_url_get_href(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_href(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_href(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_ThrowTypeError(ctx, "URL.href setter requires 1 argument");
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    const GravityStatus st = gravity_url_set_href(uw->url, s.data(), s.size());
    if (st != GRAVITY_OK) {
        return JS_ThrowTypeError(ctx, "Failed to set 'href' on 'URL': Invalid URL");
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_protocol(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_scheme(uw->url);
    if (sp.data == nullptr || sp.length == 0U) return JS_NewString(ctx, "");
    std::string proto(sp.data, sp.length);
    if (proto.back() != ':') proto.push_back(':');
    return JS_NewStringLen(ctx, proto.data(), proto.size());
}
JSValue js_url_set_protocol(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_protocol(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_username(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_username(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_username(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_username(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_password(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_password(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_password(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_password(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_host(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_host(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_host(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_host(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_hostname(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_hostname(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_hostname(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_hostname(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_port(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (!gravity_url_has_port(uw->url)) {
        return JS_NewString(ctx, "");
    }
    const std::string ps = std::to_string(gravity_url_port(uw->url));
    return JS_NewStringLen(ctx, ps.data(), ps.size());
}
JSValue js_url_set_port(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_port(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_pathname(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_pathname(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_pathname(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_pathname(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_search(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_search(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_search(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_search(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_hash(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    const GravityStrSpan sp = gravity_url_hash(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_hash(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    if (ac < 1) return JS_UNDEFINED;
    std::string s;
    if (!js_to_usv_string(ctx, av[0], &s)) return JS_EXCEPTION;
    (void)gravity_url_set_hash(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_origin(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    /* WHATWG URL §6.1 / HTML §7.5: serialize tuple origin as "scheme://host[:port]" or "null".
       Port is included whenever it differs from the scheme's default port (handles explicit :0
       and blob: URLs carrying a non-default inner port). */
    const GravityOrigin orig = gravity_url_origin(uw->url);
    std::string orig_s = "null";
    if (!orig.is_opaque && orig.scheme.data != nullptr && orig.scheme.length > 0U &&
        orig.host.data != nullptr && orig.host.length > 0U) {
        const std::string_view sch(orig.scheme.data, orig.scheme.length);
        orig_s.assign(sch);
        orig_s.append("://");
        orig_s.append(orig.host.data, orig.host.length);
        const uint16_t def_port = default_port_for_origin_scheme(sch);
        if (def_port != kUrlOriginDefaultPortNone && orig.port != def_port) {
            orig_s.push_back(':');
            orig_s.append(std::to_string(orig.port));
        }
    }
    return JS_NewStringLen(ctx, orig_s.data(), orig_s.size());
}
JSValue js_url_get_search_params(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = require_url_wrap(ctx, tv);
    if (uw == nullptr) return JS_EXCEPTION;
    JSValue cached = JS_GetPropertyStr(ctx, tv, "_gravitySp");
    if (JS_IsObject(cached)) return cached;
    JS_FreeValue(ctx, cached);
    GravityUrlSearchParams* live_p = gravity_url_search_params(uw->url);
    JSValue sp_obj = make_url_search_params_js(ctx, vm, live_p, false, tv);
    if (JS_IsObject(sp_obj)) {
        (void)JS_DefinePropertyValueStr(ctx, const_cast<JSValue&>(tv), "_gravitySp", JS_DupValue(ctx, sp_obj), 0);
    }
    return sp_obj;
}
JSValue js_url_can_parse(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "Failed to execute 'canParse' on 'URL': 1 argument required");
    }
    std::string inp;
    if (!js_to_usv_string(ctx, argv[0], &inp)) return JS_EXCEPTION;
    GravityUrl* base_u = nullptr;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        std::string bs;
        if (!js_to_usv_string(ctx, argv[1], &bs)) return JS_EXCEPTION;
        if (gravity_url_parse(bs.data(), bs.size(), nullptr, nullptr, &base_u) != GRAVITY_OK ||
            base_u == nullptr) {
            return JS_FALSE;
        }
    }
    const bool ok = gravity_url_can_parse(inp.data(), inp.size(), base_u);
    gravity_url_destroy(base_u);
    return JS_NewBool(ctx, ok);
}

/* WHATWG URL §6.1: static URL.parse(url, base) -> URL | null */
JSValue js_url_parse_static(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "Failed to execute 'parse' on 'URL': 1 argument required");
    }
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::string inp;
    if (!js_to_usv_string(ctx, argv[0], &inp)) return JS_EXCEPTION;
    GravityUrl* base_u = nullptr;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        std::string bs;
        if (!js_to_usv_string(ctx, argv[1], &bs)) return JS_EXCEPTION;
        if (gravity_url_parse(bs.data(), bs.size(), nullptr, nullptr, &base_u) != GRAVITY_OK ||
            base_u == nullptr) {
            return JS_NULL;
        }
    }
    GravityUrl* parsed = nullptr;
    const GravityStatus st = gravity_url_parse(inp.data(), inp.size(), base_u, nullptr, &parsed);
    gravity_url_destroy(base_u);
    if (st != GRAVITY_OK || parsed == nullptr) return JS_NULL;
    JSValue obj = JS_NewObjectClass(ctx, vm->url_class_id);
    if (JS_IsException(obj)) {
        gravity_url_destroy(parsed);
        return obj;
    }
    JS_SetOpaque(obj, new JsUrlWrap{parsed});
    return obj;
}

JSValue js_url_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "Failed to construct 'URL': 1 argument required");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::string inp;
    if (!js_to_usv_string(ctx, argv[0], &inp)) return JS_EXCEPTION;
    GravityUrl* base_u = nullptr;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        std::string bs;
        if (!js_to_usv_string(ctx, argv[1], &bs)) return JS_EXCEPTION;
        if (gravity_url_parse(bs.data(), bs.size(), nullptr, nullptr, &base_u) != GRAVITY_OK ||
            base_u == nullptr) {
            return JS_ThrowTypeError(ctx, "Failed to construct 'URL': Invalid base URL");
        }
    }
    GravityUrl* parsed = nullptr;
    const GravityStatus st = gravity_url_parse(inp.data(), inp.size(), base_u, nullptr, &parsed);
    gravity_url_destroy(base_u);
    if (st != GRAVITY_OK || parsed == nullptr) {
        return JS_ThrowTypeError(ctx, "Failed to construct 'URL': Invalid URL");
    }
    JSValue proto = JS_UNDEFINED;
    if (JS_IsObject(new_target)) {
        proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto)) {
            gravity_url_destroy(parsed);
            return JS_EXCEPTION;
        }
    }
    JSValue obj = JS_IsObject(proto)
                      ? JS_NewObjectProtoClass(ctx, proto, vm->url_class_id)
                      : JS_NewObjectClass(ctx, vm->url_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
        gravity_url_destroy(parsed);
        return obj;
    }
    JS_SetOpaque(obj, new JsUrlWrap{parsed});
    return obj;
}

bool append_pair_from_iterable(JSContext* ctx, JSValueConst item, GravityUrlSearchParams* p) {
    if (!JS_IsObject(item) || JS_IsNull(item)) {
        (void)JS_ThrowTypeError(ctx, "URLSearchParams sequence entry must be an iterable pair");
        return false;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue sym_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue sym_iter = JS_GetPropertyStr(ctx, sym_ctor, "iterator");
    JSAtom iter_atom = JS_ValueToAtom(ctx, sym_iter);
    JS_FreeValue(ctx, sym_iter);
    JS_FreeValue(ctx, sym_ctor);
    JS_FreeValue(ctx, global);

    JSValue iter_fn = JS_GetProperty(ctx, item, iter_atom);
    JS_FreeAtom(ctx, iter_atom);
    if (JS_IsException(iter_fn)) return false;
    if (!JS_IsFunction(ctx, iter_fn)) {
        JS_FreeValue(ctx, iter_fn);
        (void)JS_ThrowTypeError(ctx, "URLSearchParams tuple is not iterable");
        return false;
    }
    JSValue it = JS_Call(ctx, iter_fn, item, 0, nullptr);
    JS_FreeValue(ctx, iter_fn);
    if (JS_IsException(it)) return false;
    JSValue next_fn = JS_GetPropertyStr(ctx, it, "next");
    if (JS_IsException(next_fn) || !JS_IsFunction(ctx, next_fn)) {
        JS_FreeValue(ctx, next_fn);
        JS_FreeValue(ctx, it);
        (void)JS_ThrowTypeError(ctx, "Iterator has no next() method");
        return false;
    }
    std::string vals[kUrlSearchPairArity];
    uint32_t count = 0U;
    bool ok = true;
    for (;;) {
        JSValue step = JS_Call(ctx, next_fn, it, 0, nullptr);
        if (JS_IsException(step)) { ok = false; break; }
        JSValue done_v = JS_GetPropertyStr(ctx, step, "done");
        const int is_done = JS_ToBool(ctx, done_v);
        JS_FreeValue(ctx, done_v);
        if (is_done < 0) { JS_FreeValue(ctx, step); ok = false; break; }
        if (is_done != 0) { JS_FreeValue(ctx, step); break; }
        JSValue val_v = JS_GetPropertyStr(ctx, step, "value");
        JS_FreeValue(ctx, step);
        if (JS_IsException(val_v)) { ok = false; break; }
        if (count >= kUrlSearchPairArity) {
            JS_FreeValue(ctx, val_v);
            (void)JS_ThrowTypeError(ctx, "URLSearchParams tuple must have exactly 2 elements");
            ok = false;
            break;
        }
        if (!js_to_usv_string(ctx, val_v, &vals[count])) {
            JS_FreeValue(ctx, val_v);
            ok = false;
            break;
        }
        JS_FreeValue(ctx, val_v);
        ++count;
    }
    JS_FreeValue(ctx, next_fn);
    JS_FreeValue(ctx, it);
    if (!ok) return false;
    if (count != kUrlSearchPairArity) {
        (void)JS_ThrowTypeError(ctx, "URLSearchParams tuple must have exactly 2 elements");
        return false;
    }
    (void)gravity_url_search_params_append(p, vals[0].data(), vals[0].size(), vals[1].data(), vals[1].size());
    return true;
}

JSValue js_params_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityUrlSearchParams* p = nullptr;
    if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
        p = gravity_url_search_params_create("", 0U, nullptr);
        if (p == nullptr) return JS_ThrowTypeError(ctx, "OOM");

        JSValue global = JS_GetGlobalObject(ctx);
        JSValue sym_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
        JSValue sym_iter = JS_GetPropertyStr(ctx, sym_ctor, "iterator");
        JSAtom iter_atom = JS_ValueToAtom(ctx, sym_iter);
        JS_FreeValue(ctx, sym_iter);
        JS_FreeValue(ctx, sym_ctor);
        JS_FreeValue(ctx, global);

        JSValue iter_fn = JS_GetProperty(ctx, argv[0], iter_atom);
        JS_FreeAtom(ctx, iter_atom);
        if (JS_IsException(iter_fn)) {
            gravity_url_search_params_destroy(p);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(iter_fn) && !JS_IsNull(iter_fn)) {
            if (!JS_IsFunction(ctx, iter_fn)) {
                JS_FreeValue(ctx, iter_fn);
                gravity_url_search_params_destroy(p);
                return JS_ThrowTypeError(ctx, "URLSearchParams init Symbol.iterator is not callable");
            }
            JSValue it = JS_Call(ctx, iter_fn, argv[0], 0, nullptr);
            JS_FreeValue(ctx, iter_fn);
            if (JS_IsException(it)) {
                gravity_url_search_params_destroy(p);
                return JS_EXCEPTION;
            }
            JSValue next_fn = JS_GetPropertyStr(ctx, it, "next");
            if (JS_IsException(next_fn) || !JS_IsFunction(ctx, next_fn)) {
                JS_FreeValue(ctx, next_fn);
                JS_FreeValue(ctx, it);
                gravity_url_search_params_destroy(p);
                return JS_ThrowTypeError(ctx, "Iterator has no next() method");
            }
            size_t iter_cnt = 0U;
            bool ok = true;
            while (iter_cnt < kUrlMaxIterEntries) {
                JSValue step = JS_Call(ctx, next_fn, it, 0, nullptr);
                if (JS_IsException(step)) { ok = false; break; }
                JSValue done_v = JS_GetPropertyStr(ctx, step, "done");
                const int is_done = JS_ToBool(ctx, done_v);
                JS_FreeValue(ctx, done_v);
                if (is_done < 0) { JS_FreeValue(ctx, step); ok = false; break; }
                if (is_done != 0) { JS_FreeValue(ctx, step); break; }
                JSValue item = JS_GetPropertyStr(ctx, step, "value");
                JS_FreeValue(ctx, step);
                if (JS_IsException(item)) { ok = false; break; }
                const bool pair_ok = append_pair_from_iterable(ctx, item, p);
                JS_FreeValue(ctx, item);
                if (!pair_ok) { ok = false; break; }
                ++iter_cnt;
            }
            JS_FreeValue(ctx, next_fn);
            JS_FreeValue(ctx, it);
            if (!ok) {
                gravity_url_search_params_destroy(p);
                return JS_EXCEPTION;
            }
        } else {
            JS_FreeValue(ctx, iter_fn);
            JSPropertyEnum* ptab = nullptr;
            uint32_t plen = 0U;
            if (JS_GetOwnPropertyNames(
                    ctx, &ptab, &plen, argv[0], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                bool ok = true;
                for (uint32_t i = 0U; i < plen; ++i) {
                    if (ok) {
                        JSValue k_val = JS_AtomToString(ctx, ptab[i].atom);
                        std::string ks;
                        std::string vs;
                        if (!js_to_usv_string(ctx, k_val, &ks)) {
                            ok = false;
                        } else {
                            JSValue v = JS_GetProperty(ctx, argv[0], ptab[i].atom);
                            if (JS_IsException(v) || !js_to_usv_string(ctx, v, &vs)) {
                                ok = false;
                            } else {
                                (void)gravity_url_search_params_append(
                                    p, ks.data(), ks.size(), vs.data(), vs.size());
                            }
                            JS_FreeValue(ctx, v);
                        }
                        JS_FreeValue(ctx, k_val);
                    }
                    JS_FreeAtom(ctx, ptab[i].atom);
                }
                js_free(ctx, ptab);
                if (!ok) {
                    gravity_url_search_params_destroy(p);
                    return JS_EXCEPTION;
                }
            }
        }
    } else {
        std::string q;
        if (argc >= 1 && !JS_IsUndefined(argv[0])) {
            if (!js_to_usv_string(ctx, argv[0], &q)) return JS_EXCEPTION;
        }
        const char* qp = (!q.empty() && q[0] == '?') ? (q.data() + 1U) : q.data();
        const size_t ql = (!q.empty() && q[0] == '?') ? (q.size() - 1U) : q.size();
        p = gravity_url_search_params_create(qp, ql, nullptr);
    }
    return make_url_search_params_js(ctx, vm, p, true, JS_UNDEFINED);
}

} /* namespace */

void register_svg_url_classes(QuickJsVmState* vm) {
    JS_NewClassID(vm->rt, &vm->url_class_id);
    JSClassDef url_def{"URL", &url_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->url_class_id, &url_def);

    JS_NewClassID(vm->rt, &vm->params_class_id);
    JSClassDef prm_def{"URLSearchParams", &params_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->params_class_id, &prm_def);
}

void register_svg_url_bindings(QuickJsVmState* vm, JSContext* ctx, JSValue global) {
    JSValue url_proto = JS_NewObject(ctx);
    def_prop(ctx, url_proto, "href", &js_url_get_href, &js_url_set_href);
    def_prop(ctx, url_proto, "protocol", &js_url_get_protocol, &js_url_set_protocol);
    def_prop(ctx, url_proto, "username", &js_url_get_username, &js_url_set_username);
    def_prop(ctx, url_proto, "password", &js_url_get_password, &js_url_set_password);
    def_prop(ctx, url_proto, "host", &js_url_get_host, &js_url_set_host);
    def_prop(ctx, url_proto, "hostname", &js_url_get_hostname, &js_url_set_hostname);
    def_prop(ctx, url_proto, "port", &js_url_get_port, &js_url_set_port);
    def_prop(ctx, url_proto, "pathname", &js_url_get_pathname, &js_url_set_pathname);
    def_prop(ctx, url_proto, "search", &js_url_get_search, &js_url_set_search);
    def_prop(ctx, url_proto, "hash", &js_url_get_hash, &js_url_set_hash);
    def_prop(ctx, url_proto, "origin", &js_url_get_origin, nullptr);
    def_prop(ctx, url_proto, "searchParams", &js_url_get_search_params, nullptr);
    JS_SetPropertyStr(ctx, url_proto, "toString", JS_NewCFunction(ctx, &js_url_to_string, "toString", 0));
    JS_SetPropertyStr(ctx, url_proto, "toJSON", JS_NewCFunction(ctx, &js_url_to_string, "toJSON", 0));
    JS_SetPropertyStr(ctx, url_proto, "valueOf", JS_NewCFunction(ctx, &js_url_to_string, "valueOf", 0));
    JS_SetClassProto(ctx, vm->url_class_id, JS_DupValue(ctx, url_proto));
    JSValue url_ctor = JS_NewCFunction2(ctx, &js_url_ctor, "URL", 1, JS_CFUNC_constructor, 0);
    JS_SetPropertyStr(ctx, url_ctor, "canParse", JS_NewCFunction(ctx, &js_url_can_parse, "canParse", 1));
    JS_SetPropertyStr(ctx, url_ctor, "parse", JS_NewCFunction(ctx, &js_url_parse_static, "parse", 1));
    JS_SetConstructor(ctx, url_ctor, url_proto);
    JS_SetPropertyStr(ctx, global, "URL", url_ctor);
    JS_FreeValue(ctx, url_proto);

    JSValue params_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, params_proto, "get", JS_NewCFunction(ctx, &js_params_get, "get", 1));
    JS_SetPropertyStr(ctx, params_proto, "getAll", JS_NewCFunction(ctx, &js_params_get_all, "getAll", 1));
    JS_SetPropertyStr(ctx, params_proto, "has", JS_NewCFunction(ctx, &js_params_has, "has", 1));
    JS_SetPropertyStr(ctx, params_proto, "set", JS_NewCFunction(ctx, &js_params_set, "set", 2));
    JS_SetPropertyStr(ctx, params_proto, "append", JS_NewCFunction(ctx, &js_params_append, "append", 2));
    JS_SetPropertyStr(ctx, params_proto, "delete", JS_NewCFunction(ctx, &js_params_delete, "delete", 1));
    JS_SetPropertyStr(ctx, params_proto, "sort", JS_NewCFunction(ctx, &js_params_sort, "sort", 0));
    JS_SetPropertyStr(ctx, params_proto, "toString", JS_NewCFunction(ctx, &js_params_to_string, "toString", 0));
    JS_SetPropertyStr(ctx, params_proto, "_entries", JS_NewCFunction(ctx, &js_params_entries_arr, "_entries", 0));
    JS_SetPropertyStr(ctx, params_proto, "_entryAt", JS_NewCFunction(ctx, &js_params_entry_at, "_entryAt", 1));
    JS_SetPropertyStr(ctx, params_proto, "forEach", JS_NewCFunction(ctx, &js_params_foreach, "forEach", 1));
    {
        JSAtom sz_atom = JS_NewAtom(ctx, "size");
        (void)JS_DefinePropertyGetSet(
            ctx, params_proto, sz_atom, JS_NewCFunction(ctx, &js_params_get_size, "get size", 0),
            JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
        JS_FreeAtom(ctx, sz_atom);
    }
    JS_SetClassProto(ctx, vm->params_class_id, JS_DupValue(ctx, params_proto));
    JSValue params_ctor = JS_NewCFunction2(ctx, &js_params_ctor, "URLSearchParams", 0, JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, params_ctor, params_proto);
    JS_SetPropertyStr(ctx, global, "URLSearchParams", params_ctor);
    JS_FreeValue(ctx, params_proto);

    if (vm->host.get_page_url != nullptr) {
        const GravityStrSpan pu = vm->host.get_page_url(vm->host.host_ctx);
        JSValue pu_val = JS_NewStringLen(ctx, pu.data ? pu.data : "", pu.length);
        JSValue loc = js_url_ctor(ctx, JS_UNDEFINED, 1, &pu_val);
        JS_FreeValue(ctx, pu_val);
        if (!JS_IsException(loc)) JS_SetPropertyStr(ctx, global, "location", loc);
        else JS_FreeValue(ctx, loc);
    }
}

static void install_geometry_interfaces_post_boot(QuickJsVmState* vm);
static void install_svg_types_post_boot(QuickJsVmState* vm);
static void install_svg_geom_hittest_post_boot(QuickJsVmState* vm);
static void install_svg_elements_and_text_post_boot(QuickJsVmState* vm);
static void install_svg_smil_post_boot(QuickJsVmState* vm);

void install_svg_url_post_boot(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr) return;
    static constexpr std::string_view kUrlPostBoot =
        "(function(){\n"
        "  if (globalThis.URL && globalThis.URL.prototype) {\n"
        "    Object.defineProperty(globalThis.URL.prototype, Symbol.toStringTag, { value: 'URL', configurable: true });\n"
        "  }\n"
        "  if (globalThis.URLSearchParams && globalThis.URLSearchParams.prototype) {\n"
        "    Object.defineProperty(globalThis.URLSearchParams.prototype, Symbol.toStringTag, { value: 'URLSearchParams', configurable: true });\n"
        "  }\n"
        "  /* HTML Living Standard: Window.length is [Replaceable] */\n"
        "  const _winLenDesc = Object.getOwnPropertyDescriptor(globalThis, 'length');\n"
        "  if (_winLenDesc && _winLenDesc.get && !_winLenDesc.set && _winLenDesc.configurable) {\n"
        "    Object.defineProperty(globalThis, 'length', {\n"
        "      get: _winLenDesc.get,\n"
        "      set(v){ Object.defineProperty(this, 'length', { value: v, writable: true, enumerable: true, configurable: true }); },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "  }\n"
        "  const _docBaseUrl = (el) => {\n"
        "    const d = (el && el.ownerDocument) || globalThis.document;\n"
        "    const fallback = (d && d.URL) ? String(d.URL) : (globalThis._gravityCurHref ? globalThis._gravityCurHref() : 'about:blank');\n"
        "    if (d && d.querySelector) {\n"
        "      const b = d.querySelector('base[href]');\n"
        "      if (b) {\n"
        "        const rawB = b.getAttributeNS ? b.getAttributeNS(null, 'href') : b.getAttribute('href');\n"
        "        if (rawB !== null) { try { return new globalThis.URL(rawB, fallback).href; } catch(_) {} }\n"
        "      }\n"
        "    }\n"
        "    return fallback;\n"
        "  };\n"
        "  if (globalThis.HTMLBaseElement && globalThis.HTMLBaseElement.prototype) {\n"
        "    Object.defineProperty(globalThis.HTMLBaseElement.prototype, 'href', {\n"
        "      get(){\n"
        "        if (!this.hasAttributeNS(null, 'href')) return '';\n"
        "        const raw = this.getAttributeNS(null, 'href') || '';\n"
        "        const d = this.ownerDocument || globalThis.document;\n"
        "        const fb = (d && d.URL) ? String(d.URL) : (globalThis._gravityCurHref ? globalThis._gravityCurHref() : 'about:blank');\n"
        "        try { return new globalThis.URL(raw, fb).href; } catch(_) { return raw; }\n"
        "      },\n"
        "      set(v){ this.setAttributeNS(null, 'href', String(v)); },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "    Object.defineProperty(globalThis.HTMLBaseElement.prototype, 'target', {\n"
        "      get(){ return this.getAttributeNS(null, 'target') || ''; },\n"
        "      set(v){ this.setAttributeNS(null, 'target', String(v)); },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "  }\n"
        "  const _validateUrlOrSyntax = (raw, el, DomExcCtor) => {\n"
        "    const s = String(raw);\n"
        "    const base = _docBaseUrl(el);\n"
        "    try { return new globalThis.URL(s, base).href; }\n"
        "    catch(_) { const C = DomExcCtor || globalThis.DOMException; throw new C('Invalid URL: ' + s, 'SyntaxError'); }\n"
        "  };\n"
        "  if (globalThis.XMLHttpRequest && globalThis.XMLHttpRequest.prototype && globalThis.XMLHttpRequest.prototype.open) {\n"
        "    const _origOpen = globalThis.XMLHttpRequest.prototype.open;\n"
        "    globalThis.XMLHttpRequest.prototype.open = function(method, url, ...rest) {\n"
        "      if (arguments.length >= 2) _validateUrlOrSyntax(url, null, globalThis.DOMException);\n"
        "      return _origOpen.call(this, method, url, ...rest);\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.navigator) {\n"
        "    globalThis.navigator.sendBeacon = function(url, data) {\n"
        "      if (arguments.length < 1) throw new TypeError('sendBeacon requires 1 argument');\n"
        "      const parsed = new globalThis.URL(String(url), _docBaseUrl(null));\n"
        "      if (parsed.protocol !== 'http:' && parsed.protocol !== 'https:') {\n"
        "        throw new TypeError('sendBeacon only supports HTTP(S) URLs');\n"
        "      }\n"
        "      return true;\n"
        "    };\n"
        "  }\n"
        "  if (typeof globalThis.open === 'function') {\n"
        "    const _origWinOpen = globalThis.open;\n"
        "    globalThis.open = function(url, ...rest) {\n"
        "      if (arguments.length >= 1 && url !== undefined) {\n"
        "        const s = String(url);\n"
        "        if (s !== '') _validateUrlOrSyntax(s, null, globalThis.DOMException);\n"
        "      }\n"
        "      return _origWinOpen.call(this, url, ...rest);\n"
        "    };\n"
        "  }\n"
        "  const _cwDesc = globalThis.Element && Object.getOwnPropertyDescriptor(globalThis.Element.prototype, 'contentWindow');\n"
        "  if (_cwDesc && _cwDesc.get) {\n"
        "    Object.defineProperty(globalThis.Element.prototype, 'contentWindow', {\n"
        "      get() {\n"
        "        const cw = _cwDesc.get.call(this);\n"
        "        if (cw && !cw._gravityLocUrlValidated) {\n"
        "          const el = this;\n"
        "          const origLocDesc = Object.getOwnPropertyDescriptor(cw, 'location');\n"
        "          if (origLocDesc && origLocDesc.configurable) {\n"
        "            const origLocObj = origLocDesc.get ? origLocDesc.get.call(cw) : null;\n"
        "            const origSet = origLocDesc.set;\n"
        "            const wrapNav = (v) => {\n"
        "              const resolved = _validateUrlOrSyntax(v, el, cw.DOMException || globalThis.DOMException);\n"
        "              if (origSet) origSet.call(cw, resolved);\n"
        "            };\n"
        "            const wrappedLoc = origLocObj ? {\n"
        "              get href(){ return origLocObj.href; },\n"
        "              set href(v){ wrapNav(v); },\n"
        "              assign(v){ wrapNav(v); },\n"
        "              replace(v){ wrapNav(v); },\n"
        "              toString(){ return origLocObj.href; }\n"
        "            } : null;\n"
        "            Object.defineProperty(cw, 'location', {\n"
        "              get(){ return wrappedLoc || origLocObj; },\n"
        "              set(v){ wrapNav(v); },\n"
        "              configurable: true\n"
        "            });\n"
        "          }\n"
        "          Object.defineProperty(cw, '_gravityLocUrlValidated', { value: true, configurable: true });\n"
        "        }\n"
        "        return cw;\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "})();\n";
    eval_boot_script(vm, kUrlPostBoot, "<gravity-url-post-boot>");
    install_geometry_interfaces_post_boot(vm);
    install_svg_types_post_boot(vm);
    install_svg_geom_hittest_post_boot(vm);
    install_svg_elements_and_text_post_boot(vm);
    install_svg_smil_post_boot(vm);
}

/* Geometry Interfaces Level 1: DOMPoint, DOMRect, DOMMatrix (2D + 3D 4x4 algebra) + SVG aliases */
static void install_geometry_interfaces_post_boot(QuickJsVmState* vm) {
    static constexpr std::string_view kGeomJs0 =
        "(function(){\n"
        "  const DEG2RAD = Math.PI / 180, RAD2DEG = 180 / Math.PI, EPS = 1e-12;\n"
        "  const MAT_LEN = 16, MAT2D_LEN = 6;\n"
        "  const _numOr = (v, d) => { const n = Number(v); return Number.isNaN(n) ? d : n; };\n"
        "  const _zeroNorm = v => (Object.is(v, -0) ? 0 : v);\n"
        "  class DOMPointReadOnly {\n"
        "    constructor(x = 0, y = 0, z = 0, w = 1){\n"
        "      this._x = Number(x); this._y = Number(y); this._z = Number(z); this._w = Number(w);\n"
        "    }\n"
        "    get x(){ return this._x; } get y(){ return this._y; }\n"
        "    get z(){ return this._z; } get w(){ return this._w; }\n"
        "    matrixTransform(matrix){\n"
        "      const dm = DOMMatrixReadOnly.fromMatrix(matrix || {});\n"
        "      return dm.transformPoint(this);\n"
        "    }\n"
        "    toJSON(){ return { x: this.x, y: this.y, z: this.z, w: this.w }; }\n"
        "    static fromPoint(o = {}){\n"
        "      const p = o || {};\n"
        "      return new this(p.x !== undefined ? p.x : 0, p.y !== undefined ? p.y : 0, p.z !== undefined ? p.z : 0, p.w !== undefined ? p.w : 1);\n"
        "    }\n"
        "  }\n"
        "  class DOMPoint extends DOMPointReadOnly {\n"
        "    get x(){ return this._x; } set x(v){ this._x = Number(v); if (this._onMut) this._onMut(); }\n"
        "    get y(){ return this._y; } set y(v){ this._y = Number(v); if (this._onMut) this._onMut(); }\n"
        "    get z(){ return this._z; } set z(v){ this._z = Number(v); if (this._onMut) this._onMut(); }\n"
        "    get w(){ return this._w; } set w(v){ this._w = Number(v); if (this._onMut) this._onMut(); }\n"
        "  }\n"
        "  class DOMRectReadOnly {\n"
        "    constructor(x = 0, y = 0, w = 0, h = 0){\n"
        "      this._x = Number(x); this._y = Number(y); this._w = Number(w); this._h = Number(h);\n"
        "    }\n"
        "    get x(){ return this._x; } get y(){ return this._y; }\n"
        "    get width(){ return this._w; } get height(){ return this._h; }\n"
        "    get top(){ return Math.min(this.y, this.y + this.height); }\n"
        "    get bottom(){ return Math.max(this.y, this.y + this.height); }\n"
        "    get left(){ return Math.min(this.x, this.x + this.width); }\n"
        "    get right(){ return Math.max(this.x, this.x + this.width); }\n"
        "    toJSON(){ return { x: this.x, y: this.y, width: this.width, height: this.height, top: this.top, right: this.right, bottom: this.bottom, left: this.left }; }\n"
        "    static fromRect(o = {}){\n"
        "      const r = o || {};\n"
        "      return new this(r.x !== undefined ? r.x : 0, r.y !== undefined ? r.y : 0, r.width !== undefined ? r.width : 0, r.height !== undefined ? r.height : 0);\n"
        "    }\n"
        "  }\n"
        "  class DOMRect extends DOMRectReadOnly {\n"
        "    get x(){ return this._x; } set x(v){ this._x = Number(v); if (this._onMut) this._onMut(); }\n"
        "    get y(){ return this._y; } set y(v){ this._y = Number(v); if (this._onMut) this._onMut(); }\n"
        "    get width(){ return this._w; } set width(v){ this._w = Number(v); if (this._onMut) this._onMut(); }\n"
        "    get height(){ return this._h; } set height(v){ this._h = Number(v); if (this._onMut) this._onMut(); }\n"
        "  }\n"
        "  const _idMat = () => new Float64Array([1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]);\n"
        "  const _mul4 = (a, b) => {\n"
        "    const r = new Float64Array(MAT_LEN);\n"
        "    for (let col = 0; col < 4; col++) {\n"
        "      const c4 = col * 4;\n"
        "      for (let row = 0; row < 4; row++) {\n"
        "        r[c4 + row] = a[row]*b[c4] + a[4 + row]*b[c4 + 1] + a[8 + row]*b[c4 + 2] + a[12 + row]*b[c4 + 3];\n"
        "      }\n"
        "    }\n"
        "    return r;\n"
        "  };\n"
        "  const _inv4 = (m, is2d) => {\n"
        "    const o = new Float64Array(MAT_LEN);\n"
        "    if (is2d) {\n"
        "      const a = m[0], b = m[1], c = m[4], d = m[5], e = m[12], f = m[13];\n"
        "      const det = a * d - b * c;\n"
        "      if (!Number.isFinite(det) || det === 0) { o.fill(NaN); return { m: o, ok: false }; }\n"
        "      const inv = 1 / det;\n"
        "      o[0] = d * inv; o[1] = -b * inv; o[4] = -c * inv; o[5] = a * inv;\n"
        "      o[10] = 1; o[12] = (c * f - d * e) * inv; o[13] = (b * e - a * f) * inv; o[15] = 1;\n"
        "      return { m: o, ok: true };\n"
        "    }\n"
        "    const a00=m[0],a01=m[1],a02=m[2],a03=m[3],a10=m[4],a11=m[5],a12=m[6],a13=m[7];\n"
        "    const a20=m[8],a21=m[9],a22=m[10],a23=m[11],a30=m[12],a31=m[13],a32=m[14],a33=m[15];\n"
        "    const b00=a00*a11-a01*a10, b01=a00*a12-a02*a10, b02=a00*a13-a03*a10;\n"
        "    const b03=a01*a12-a02*a11, b04=a01*a13-a03*a11, b05=a02*a13-a03*a12;\n"
        "    const b06=a20*a31-a21*a30, b07=a20*a32-a22*a30, b08=a20*a33-a23*a30;\n"
        "    const b09=a21*a32-a22*a31, b10=a21*a33-a23*a31, b11=a22*a33-a23*a32;\n"
        "    const det = b00*b11 - b01*b10 + b02*b09 + b03*b08 - b04*b07 + b05*b06;\n"
        "    if (!Number.isFinite(det) || det === 0) { o.fill(NaN); return { m: o, ok: false }; }\n"
        "    const id = 1 / det;\n"
        "    o[0]=(a11*b11-a12*b10+a13*b09)*id; o[1]=(a02*b10-a01*b11-a03*b09)*id;\n"
        "    o[2]=(a31*b05-a32*b04+a33*b03)*id; o[3]=(a22*b04-a21*b05-a23*b03)*id;\n"
        "    o[4]=(a12*b08-a10*b11-a13*b07)*id; o[5]=(a00*b11-a02*b08+a03*b07)*id;\n"
        "    o[6]=(a32*b02-a30*b05-a33*b01)*id; o[7]=(a20*b05-a22*b02+a23*b01)*id;\n"
        "    o[8]=(a10*b10-a11*b08+a13*b06)*id; o[9]=(a01*b08-a00*b10-a03*b06)*id;\n"
        "    o[10]=(a30*b04-a31*b02+a33*b00)*id; o[11]=(a21*b02-a20*b04-a23*b00)*id;\n"
        "    o[12]=(a11*b07-a10*b09-a12*b06)*id; o[13]=(a00*b09-a01*b07+a02*b06)*id;\n"
        "    o[14]=(a31*b01-a30*b03-a32*b00)*id; o[15]=(a20*b03-a21*b01+a22*b00)*id;\n"
        "    return { m: o, ok: true };\n"
        "  };\n"
        "  const _parseAngleDeg = (tok) => {\n"
        "    const m = String(tok||'').trim().match(/^([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:e[+-]?\\d+)?)(deg|rad|grad|turn)?$/i);\n"
        "    if (!m) return null;\n"
        "    const v = parseFloat(m[1]), u = (m[2]||'').toLowerCase();\n"
        "    if (!u) return v === 0 ? 0 : null;\n"
        "    if (u === 'deg') return v; if (u === 'rad') return v * RAD2DEG;\n"
        "    if (u === 'grad') return v * 0.9; if (u === 'turn') return v * 360;\n"
        "    return null;\n"
        "  };\n"
        "  const _parseLenPx = (tok) => {\n"
        "    const m = String(tok||'').trim().match(/^([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:e[+-]?\\d+)?)(px|cm|mm|in|pt|pc)?$/i);\n"
        "    if (!m) return null;\n"
        "    const v = parseFloat(m[1]), u = (m[2]||'').toLowerCase();\n"
        "    if (!u) return v === 0 ? 0 : null;\n"
        "    const sc = { px:1, in:96, cm:96/2.54, mm:96/25.4, pt:96/72, pc:16 };\n"
        "    return v * (sc[u] || 1);\n"
        "  };\n"
        "  const _parseNum = (tok) => {\n"
        "    const m = String(tok||'').trim().match(/^([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:e[+-]?\\d+)?)$/i);\n"
        "    return m ? parseFloat(m[1]) : null;\n"
        "  };\n"
        "  const _parseCssTransformToMat = (str) => {\n"
        "    const s = String(str || '').trim();\n"
        "    const res = new DOMMatrix();\n"
        "    if (!s || s.toLowerCase() === 'none') return res;\n"
        "    let pos = 0;\n"
        "    while (pos < s.length) {\n"
        "      while (pos < s.length && /\\s/.test(s[pos])) pos++;\n"
        "      if (pos >= s.length) break;\n"
        "      const fm = s.slice(pos).match(/^([a-zA-Z0-9_-]+)\\s*\\(([^)]*)\\)/);\n"
        "      if (!fm) throw new DOMException('Invalid transform string', 'SyntaxError');\n"
        "      pos += fm[0].length;\n"
        "      const fn = fm[1].toLowerCase();\n"
        "      const rawArgs = fm[2].trim();\n"
        "      const args = rawArgs ? rawArgs.split(',').map(x => x.trim()) : [];\n"
        "      if (args.some(a => a === '')) throw new DOMException('Invalid transform args', 'SyntaxError');\n"
        "      if (fn === 'matrix' && args.length === MAT2D_LEN) {\n"
        "        const ns = args.map(_parseNum); if (ns.some(x => x === null)) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        const o = new DOMMatrix(ns); res.multiplySelf(o);\n"
        "      } else if (fn === 'matrix3d' && args.length === MAT_LEN) {\n"
        "        const ns = args.map(_parseNum); if (ns.some(x => x === null)) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        const o = new DOMMatrix(ns); res.multiplySelf(o);\n"
        "      } else if (fn === 'translate' && (args.length === 1 || args.length === 2)) {\n"
        "        const x = _parseLenPx(args[0]), y = args.length === 2 ? _parseLenPx(args[1]) : 0;\n"
        "        if (x === null || y === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.translateSelf(x, y);\n"
        "      } else if (fn === 'translatex' && args.length === 1) {\n"
        "        const x = _parseLenPx(args[0]); if (x === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.translateSelf(x, 0);\n"
        "      } else if (fn === 'translatey' && args.length === 1) {\n"
        "        const y = _parseLenPx(args[0]); if (y === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.translateSelf(0, y);\n"
        "      } else if (fn === 'translatez' && args.length === 1) {\n"
        "        const z = _parseLenPx(args[0]); if (z === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.translateSelf(0, 0, z);\n"
        "      } else if (fn === 'translate3d' && args.length === 3) {\n"
        "        const x = _parseLenPx(args[0]), y = _parseLenPx(args[1]), z = _parseLenPx(args[2]);\n"
        "        if (x === null || y === null || z === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.translateSelf(x, y, z);\n"
        "      } else if (fn === 'scale' && (args.length === 1 || args.length === 2)) {\n"
        "        const sx = _parseNum(args[0]), sy = args.length === 2 ? _parseNum(args[1]) : sx;\n"
        "        if (sx === null || sy === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.scaleSelf(sx, sy);\n"
        "      } else if (fn === 'scalex' && args.length === 1) {\n"
        "        const sx = _parseNum(args[0]); if (sx === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.scaleSelf(sx, 1);\n"
        "      } else if (fn === 'scaley' && args.length === 1) {\n"
        "        const sy = _parseNum(args[0]); if (sy === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.scaleSelf(1, sy);\n"
        "      } else if (fn === 'scalez' && args.length === 1) {\n"
        "        const sz = _parseNum(args[0]); if (sz === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.scaleSelf(1, 1, sz);\n"
        "      } else if (fn === 'scale3d' && args.length === 3) {\n"
        "        const sx = _parseNum(args[0]), sy = _parseNum(args[1]), sz = _parseNum(args[2]);\n"
        "        if (sx === null || sy === null || sz === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.scaleSelf(sx, sy, sz);\n"
        "      } else if ((fn === 'rotate' || fn === 'rotatez') && args.length === 1) {\n"
        "        const a = _parseAngleDeg(args[0]); if (a === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        if (fn === 'rotatez') res.rotateAxisAngleSelf(0, 0, 1, a); else res.rotateSelf(a);\n"
        "      } else if (fn === 'rotatex' && args.length === 1) {\n"
        "        const a = _parseAngleDeg(args[0]); if (a === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.rotateAxisAngleSelf(1, 0, 0, a);\n"
        "      } else if (fn === 'rotatey' && args.length === 1) {\n"
        "        const a = _parseAngleDeg(args[0]); if (a === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.rotateAxisAngleSelf(0, 1, 0, a);\n"
        "      } else if (fn === 'rotate3d' && args.length === 4) {\n"
        "        const x=_parseNum(args[0]), y=_parseNum(args[1]), z=_parseNum(args[2]), a=_parseAngleDeg(args[3]);\n"
        "        if (x===null||y===null||z===null||a===null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.rotateAxisAngleSelf(x, y, z, a);\n"
        "      } else if (fn === 'skewx' && args.length === 1) {\n"
        "        const a = _parseAngleDeg(args[0]); if (a === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.skewXSelf(a);\n"
        "      } else if (fn === 'skewy' && args.length === 1) {\n"
        "        const a = _parseAngleDeg(args[0]); if (a === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        res.skewYSelf(a);\n"
        "      } else if (fn === 'skew' && (args.length === 1 || args.length === 2)) {\n"
        "        const ax = _parseAngleDeg(args[0]), ay = args.length === 2 ? _parseAngleDeg(args[1]) : 0;\n"
        "        if (ax === null || ay === null) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        const sm = new DOMMatrix([1, Math.tan(ay*DEG2RAD), Math.tan(ax*DEG2RAD), 1, 0, 0]); res.multiplySelf(sm);\n"
        "      } else if (fn === 'perspective' && args.length === 1) {\n"
        "        const d = _parseLenPx(args[0]); if (d === null || d <= 0) throw new DOMException('SyntaxError', 'SyntaxError');\n"
        "        const pm = new DOMMatrix([1,0,0,0, 0,1,0,0, 0,0,1,-1/d, 0,0,0,1]); res.multiplySelf(pm);\n"
        "      } else {\n"
        "        throw new DOMException('Invalid transform function: ' + fn, 'SyntaxError');\n"
        "      }\n"
        "    }\n"
        "    return res;\n"
        "  };\n";
    static constexpr std::string_view kGeomJs1 =
        "  class DOMMatrixReadOnly {\n"
        "    constructor(init){\n"
        "      this._m = _idMat(); this._is2D = true;\n"
        "      if (init === undefined) return;\n"
        "      if (typeof init === 'string') {\n"
        "        const parsed = _parseCssTransformToMat(init);\n"
        "        this._m = parsed._m; this._is2D = parsed._is2D; return;\n"
        "      }\n"
        "      if (init && typeof init[Symbol.iterator] === 'function') {\n"
        "        const arr = Array.from(init, Number);\n"
        "        if (arr.length === MAT2D_LEN) {\n"
        "          this._m[0]=arr[0]; this._m[1]=arr[1]; this._m[4]=arr[2]; this._m[5]=arr[3]; this._m[12]=arr[4]; this._m[13]=arr[5];\n"
        "          this._is2D = true; return;\n"
        "        }\n"
        "        if (arr.length === MAT_LEN) {\n"
        "          for (let i = 0; i < MAT_LEN; i++) this._m[i] = arr[i];\n"
        "          this._is2D = false; return;\n"
        "        }\n"
        "        throw new TypeError('DOMMatrix sequence must have 6 or 16 elements');\n"
        "      }\n"
        "      throw new TypeError('Invalid DOMMatrix initializer');\n"
        "    }\n"
        "    get a(){ return this._m[0]; } get b(){ return this._m[1]; }\n"
        "    get c(){ return this._m[4]; } get d(){ return this._m[5]; }\n"
        "    get e(){ return this._m[12]; } get f(){ return this._m[13]; }\n"
        "    get m11(){ return this._m[0]; } get m12(){ return this._m[1]; } get m13(){ return this._m[2]; } get m14(){ return this._m[3]; }\n"
        "    get m21(){ return this._m[4]; } get m22(){ return this._m[5]; } get m23(){ return this._m[6]; } get m24(){ return this._m[7]; }\n"
        "    get m31(){ return this._m[8]; } get m32(){ return this._m[9]; } get m33(){ return this._m[10]; } get m34(){ return this._m[11]; }\n"
        "    get m41(){ return this._m[12]; } get m42(){ return this._m[13]; } get m43(){ return this._m[14]; } get m44(){ return this._m[15]; }\n"
        "    get is2D(){ return this._is2D; }\n"
        "    get isIdentity(){\n"
        "      const m = this._m;\n"
        "      return m[0]===1&&m[1]===0&&m[2]===0&&m[3]===0&&m[4]===0&&m[5]===1&&m[6]===0&&m[7]===0&&\n"
        "             m[8]===0&&m[9]===0&&m[10]===1&&m[11]===0&&m[12]===0&&m[13]===0&&m[14]===0&&m[15]===1;\n"
        "    }\n"
        "    _cloneMut(){ const c = new DOMMatrix(); c._m.set(this._m); c._is2D = this._is2D; return c; }\n"
        "    translate(tx=0, ty=0, tz=0){ return this._cloneMut().translateSelf(tx, ty, tz); }\n"
        "    scale(sx=1, sy, sz=1, ox=0, oy=0, oz=0){ return this._cloneMut().scaleSelf(sx, sy, sz, ox, oy, oz); }\n"
        "    scaleNonUniform(sx=1, sy=1){ return this._cloneMut().scaleSelf(sx, sy, 1, 0, 0, 0); }\n"
        "    scale3d(s=1, ox=0, oy=0, oz=0){ return this._cloneMut().scale3dSelf(s, ox, oy, oz); }\n"
        "    rotate(rx=0, ry, rz){ return this._cloneMut().rotateSelf(rx, ry, rz); }\n"
        "    rotateFromVector(x=0, y=0){ return this._cloneMut().rotateFromVectorSelf(x, y); }\n"
        "    rotateAxisAngle(x=0, y=0, z=0, a=0){ return this._cloneMut().rotateAxisAngleSelf(x, y, z, a); }\n"
        "    skewX(sx=0){ return this._cloneMut().skewXSelf(sx); }\n"
        "    skewY(sy=0){ return this._cloneMut().skewYSelf(sy); }\n"
        "    multiply(other){ return this._cloneMut().multiplySelf(other); }\n"
        "    flipX(){ return this.multiply(new DOMMatrix([-1,0,0,1,0,0])); }\n"
        "    flipY(){ return this.multiply(new DOMMatrix([1,0,0,-1,0,0])); }\n"
        "    inverse(){ return this._cloneMut().invertSelf(); }\n"
        "    transformPoint(pt = {}){\n"
        "      const p = pt || {};\n"
        "      const x = _numOr(p.x, 0), y = _numOr(p.y, 0), z = _numOr(p.z, 0), w = p.w !== undefined ? _numOr(p.w, 1) : 1;\n"
        "      const m = this._m;\n"
        "      if (this._is2D && z === 0 && w === 1) {\n"
        "        return new DOMPoint(m[0]*x + m[4]*y + m[12], m[1]*x + m[5]*y + m[13], 0, 1);\n"
        "      }\n"
        "      return new DOMPoint(\n"
        "        m[0]*x + m[4]*y + m[8]*z + m[12]*w,\n"
        "        m[1]*x + m[5]*y + m[9]*z + m[13]*w,\n"
        "        m[2]*x + m[6]*y + m[10]*z + m[14]*w,\n"
        "        m[3]*x + m[7]*y + m[11]*z + m[15]*w\n"
        "      );\n"
        "    }\n"
        "    toFloat32Array(){ return new Float32Array(this._m); }\n"
        "    toFloat64Array(){ return new Float64Array(this._m); }\n"
        "    toString(){\n"
        "      for (let i = 0; i < MAT_LEN; i++) if (!Number.isFinite(this._m[i])) throw new DOMException('InvalidStateError', 'InvalidStateError');\n"
        "      const f = v => String(_zeroNorm(v));\n"
        "      if (this._is2D) return 'matrix(' + [this.a,this.b,this.c,this.d,this.e,this.f].map(f).join(', ') + ')';\n"
        "      return 'matrix3d(' + Array.from(this._m, f).join(', ') + ')';\n"
        "    }\n"
        "    toJSON(){\n"
        "      return { a:this.a,b:this.b,c:this.c,d:this.d,e:this.e,f:this.f,\n"
        "        m11:this.m11,m12:this.m12,m13:this.m13,m14:this.m14,m21:this.m21,m22:this.m22,m23:this.m23,m24:this.m24,\n"
        "        m31:this.m31,m32:this.m32,m33:this.m33,m34:this.m34,m41:this.m41,m42:this.m42,m43:this.m43,m44:this.m44,\n"
        "        is2D:this.is2D,isIdentity:this.isIdentity };\n"
        "    }\n"
        "    static fromMatrix(o = {}){\n"
        "      const d = o || {};\n"
        "      const out = new this();\n"
        "      const _svz = (a, b) => (a === b) || (Number.isNaN(a) && Number.isNaN(b));\n"
        "      const pick = (k1, k2, def) => {\n"
        "        const h1 = d[k1] !== undefined, h2 = d[k2] !== undefined;\n"
        "        if (h1 && h2 && !_svz(Number(d[k1]), Number(d[k2]))) throw new TypeError('Conflicting matrix entries');\n"
        "        return h1 ? Number(d[k1]) : (h2 ? Number(d[k2]) : def);\n"
        "      };\n"
        "      const m = out._m;\n"
        "      m[0]=pick('a','m11',1); m[1]=pick('b','m12',0); m[4]=pick('c','m21',0); m[5]=pick('d','m22',1);\n"
        "      m[12]=pick('e','m41',0); m[13]=pick('f','m42',0);\n"
        "      m[2]=d.m13!==undefined?Number(d.m13):0; m[3]=d.m14!==undefined?Number(d.m14):0;\n"
        "      m[6]=d.m23!==undefined?Number(d.m23):0; m[7]=d.m24!==undefined?Number(d.m24):0;\n"
        "      m[8]=d.m31!==undefined?Number(d.m31):0; m[9]=d.m32!==undefined?Number(d.m32):0;\n"
        "      m[10]=d.m33!==undefined?Number(d.m33):1; m[11]=d.m34!==undefined?Number(d.m34):0;\n"
        "      m[14]=d.m43!==undefined?Number(d.m43):0; m[15]=d.m44!==undefined?Number(d.m44):1;\n"
        "      const has3d = (m[2]!==0||m[3]!==0||m[6]!==0||m[7]!==0||m[8]!==0||m[9]!==0||m[10]!==1||m[11]!==0||m[14]!==0||m[15]!==1);\n"
        "      if (d.is2D === true && has3d) throw new TypeError('is2D true with 3D components');\n"
        "      out._is2D = d.is2D !== undefined ? Boolean(d.is2D) : !has3d;\n"
        "      return out;\n"
        "    }\n"
        "    static fromFloat32Array(arr){ if (!arr || arr.length !== MAT_LEN) throw new TypeError('Expected 16 elements'); return new this(arr); }\n"
        "    static fromFloat64Array(arr){ if (!arr || arr.length !== MAT_LEN) throw new TypeError('Expected 16 elements'); return new this(arr); }\n"
        "  }\n"
        "  class DOMMatrix extends DOMMatrixReadOnly {\n"
        "    _notify(){ if (this._onMut) this._onMut(); return this; }\n"
        "    get a(){ return this._m[0]; } set a(v){ this._m[0]=Number(v); this._notify(); }\n"
        "    get b(){ return this._m[1]; } set b(v){ this._m[1]=Number(v); this._notify(); }\n"
        "    get c(){ return this._m[4]; } set c(v){ this._m[4]=Number(v); this._notify(); }\n"
        "    get d(){ return this._m[5]; } set d(v){ this._m[5]=Number(v); this._notify(); }\n"
        "    get e(){ return this._m[12]; } set e(v){ this._m[12]=Number(v); this._notify(); }\n"
        "    get f(){ return this._m[13]; } set f(v){ this._m[13]=Number(v); this._notify(); }\n"
        "    get m11(){ return this._m[0]; } set m11(v){ this._m[0]=Number(v); this._notify(); }\n"
        "    get m12(){ return this._m[1]; } set m12(v){ this._m[1]=Number(v); this._notify(); }\n"
        "    get m13(){ return this._m[2]; } set m13(v){ const n=Number(v); this._m[2]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m14(){ return this._m[3]; } set m14(v){ const n=Number(v); this._m[3]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m21(){ return this._m[4]; } set m21(v){ this._m[4]=Number(v); this._notify(); }\n"
        "    get m22(){ return this._m[5]; } set m22(v){ this._m[5]=Number(v); this._notify(); }\n"
        "    get m23(){ return this._m[6]; } set m23(v){ const n=Number(v); this._m[6]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m24(){ return this._m[7]; } set m24(v){ const n=Number(v); this._m[7]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m31(){ return this._m[8]; } set m31(v){ const n=Number(v); this._m[8]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m32(){ return this._m[9]; } set m32(v){ const n=Number(v); this._m[9]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m33(){ return this._m[10]; } set m33(v){ const n=Number(v); this._m[10]=n; if(n!==1) this._is2D=false; this._notify(); }\n"
        "    get m34(){ return this._m[11]; } set m34(v){ const n=Number(v); this._m[11]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m41(){ return this._m[12]; } set m41(v){ this._m[12]=Number(v); this._notify(); }\n"
        "    get m42(){ return this._m[13]; } set m42(v){ this._m[13]=Number(v); this._notify(); }\n"
        "    get m43(){ return this._m[14]; } set m43(v){ const n=Number(v); this._m[14]=n; if(n!==0) this._is2D=false; this._notify(); }\n"
        "    get m44(){ return this._m[15]; } set m44(v){ const n=Number(v); this._m[15]=n; if(n!==1) this._is2D=false; this._notify(); }\n"
        "    multiplySelf(other){\n"
        "      const o = DOMMatrixReadOnly.fromMatrix(other || {});\n"
        "      this._m = _mul4(this._m, o._m); if (!o._is2D) this._is2D = false; return this._notify();\n"
        "    }\n"
        "    preMultiplySelf(other){\n"
        "      const o = DOMMatrixReadOnly.fromMatrix(other || {});\n"
        "      this._m = _mul4(o._m, this._m); if (!o._is2D) this._is2D = false; return this._notify();\n"
        "    }\n"
        "    translateSelf(tx=0, ty=0, tz=0){\n"
        "      const x=Number(tx), y=Number(ty), z=Number(tz);\n"
        "      const t = _idMat(); t[12]=x; t[13]=y; t[14]=z;\n"
        "      this._m = _mul4(this._m, t); if (z !== 0) this._is2D = false; return this._notify();\n"
        "    }\n"
        "    scaleSelf(sx=1, sy, sz=1, ox=0, oy=0, oz=0){\n"
        "      const x=Number(sx), y=(sy===undefined?x:Number(sy)), z=Number(sz);\n"
        "      const a=Number(ox), b=Number(oy), c=Number(oz);\n"
        "      if (a||b||c) this.translateSelf(a, b, c);\n"
        "      const s = _idMat(); s[0]=x; s[5]=y; s[10]=z;\n"
        "      this._m = _mul4(this._m, s);\n"
        "      if (z !== 1 || c !== 0) this._is2D = false;\n"
        "      if (a||b||c) this.translateSelf(-a, -b, -c);\n"
        "      return this._notify();\n"
        "    }\n"
        "    scale3dSelf(sc=1, ox=0, oy=0, oz=0){ const s=Number(sc); return this.scaleSelf(s, s, s, ox, oy, oz); }\n"
        "    rotateSelf(rx=0, ry, rz){\n"
        "      let a=Number(rx), b=ry, c=rz;\n"
        "      if (b === undefined && c === undefined) { c = a; a = 0; b = 0; }\n"
        "      else { b = Number(b || 0); c = Number(c || 0); }\n"
        "      if (a !== 0 || b !== 0) this._is2D = false;\n"
        "      if (c) this.rotateAxisAngleSelf(0, 0, 1, c);\n"
        "      if (b) this.rotateAxisAngleSelf(0, 1, 0, b);\n"
        "      if (a) this.rotateAxisAngleSelf(1, 0, 0, a);\n"
        "      return this._notify();\n"
        "    }\n"
        "    rotateFromVectorSelf(x=0, y=0){\n"
        "      const vx=Number(x), vy=Number(y);\n"
        "      if (vx === 0 && vy === 0) return this;\n"
        "      return this.rotateAxisAngleSelf(0, 0, 1, Math.atan2(vy, vx) * RAD2DEG);\n"
        "    }\n"
        "    rotateAxisAngleSelf(x=0, y=0, z=0, angle=0){\n"
        "      let vx=Number(x), vy=Number(y), vz=Number(z);\n"
        "      const len = Math.hypot(vx, vy, vz);\n"
        "      if (len < EPS) return this;\n"
        "      vx /= len; vy /= len; vz /= len;\n"
        "      const rad = Number(angle) * DEG2RAD, cs = Math.cos(rad), sn = Math.sin(rad), t = 1 - cs;\n"
        "      const r = _idMat();\n"
        "      r[0]=t*vx*vx+cs; r[1]=t*vx*vy+sn*vz; r[2]=t*vx*vz-sn*vy;\n"
        "      r[4]=t*vx*vy-sn*vz; r[5]=t*vy*vy+cs; r[6]=t*vy*vz+sn*vx;\n"
        "      r[8]=t*vx*vz+sn*vy; r[9]=t*vy*vz-sn*vx; r[10]=t*vz*vz+cs;\n"
        "      this._m = _mul4(this._m, r);\n"
        "      if (vx !== 0 || vy !== 0) this._is2D = false;\n"
        "      return this._notify();\n"
        "    }\n"
        "    skewXSelf(sx=0){ const t=_idMat(); t[4]=Math.tan(Number(sx)*DEG2RAD); this._m=_mul4(this._m,t); return this._notify(); }\n"
        "    skewYSelf(sy=0){ const t=_idMat(); t[1]=Math.tan(Number(sy)*DEG2RAD); this._m=_mul4(this._m,t); return this._notify(); }\n"
        "    invertSelf(){\n"
        "      const inv = _inv4(this._m, this._is2D);\n"
        "      this._m = inv.m; if (!inv.ok) this._is2D = false; return this._notify();\n"
        "    }\n"
        "    setMatrixValue(str){\n"
        "      const p = _parseCssTransformToMat(str); this._m = p._m; this._is2D = p._is2D; return this._notify();\n"
        "    }\n"
        "  }\n"
        "  const MAX_F32 = Math.fround(3.4028234663852886e+38);\n"
        "  const _reqSvgFloat = (v) => {\n"
        "    const n = Number(v);\n"
        "    if (!Number.isFinite(n) || Math.abs(n) > MAX_F32) throw new TypeError('Non-finite SVG float value');\n"
        "    return n;\n"
        "  };\n"
        "  class SVGPoint extends DOMPoint {\n"
        "    get x(){ if (this._ownerList) this._ownerList._sync(); return this._x; }\n"
        "    set x(v){ const n = _reqSvgFloat(v); if (this._ro) throw new DOMException('NoModificationAllowedError','NoModificationAllowedError'); if (this._ownerList) this._ownerList._sync(); this._x = n; if (this._onMut) this._onMut(); }\n"
        "    get y(){ if (this._ownerList) this._ownerList._sync(); return this._y; }\n"
        "    set y(v){ const n = _reqSvgFloat(v); if (this._ro) throw new DOMException('NoModificationAllowedError','NoModificationAllowedError'); if (this._ownerList) this._ownerList._sync(); this._y = n; if (this._onMut) this._onMut(); }\n"
        "  }\n"
        "  class SVGRect extends DOMRect {\n"
        "    get x(){ return this._x; } set x(v){ this._x = _reqSvgFloat(v); if (this._onMut) this._onMut(); }\n"
        "    get y(){ return this._y; } set y(v){ this._y = _reqSvgFloat(v); if (this._onMut) this._onMut(); }\n"
        "    get width(){ return this._w; } set width(v){ this._w = _reqSvgFloat(v); if (this._onMut) this._onMut(); }\n"
        "    get height(){ return this._h; } set height(v){ this._h = _reqSvgFloat(v); if (this._onMut) this._onMut(); }\n"
        "  }\n"
        "  globalThis.DOMPointReadOnly = DOMPointReadOnly;\n"
        "  globalThis.DOMPoint = DOMPoint;\n"
        "  globalThis.DOMRectReadOnly = DOMRectReadOnly;\n"
        "  globalThis.DOMRect = DOMRect;\n"
        "  globalThis.DOMMatrixReadOnly = DOMMatrixReadOnly;\n"
        "  globalThis.DOMMatrix = DOMMatrix;\n"
        "  globalThis.SVGPoint = SVGPoint;\n"
        "  globalThis.SVGRect = SVGRect;\n"
        "  globalThis.SVGMatrix = DOMMatrix;\n"
        "})();\n";
    std::string geom_src;
    geom_src.reserve(kGeomJs0.size() + kGeomJs1.size());
    geom_src.append(kGeomJs0);
    geom_src.append(kGeomJs1);
    eval_boot_script(vm, geom_src, "<gravity-geometry-interfaces>");
}

/* SVG 2 Basic Types, Constants, Animated Wrappers, and Synchronized Lists (SVG 2 §4.3-§4.5) */
static void install_svg_types_post_boot(QuickJsVmState* vm) {
    static constexpr std::string_view kSvgTypesPart1a =
        "(function(){\n"
        "  const SVG_NS = 'http://www.w3.org/2000/svg', XLINK_NS = 'http://www.w3.org/1999/xlink';\n"
        "  const PX_PER_IN = 96, CM_PER_IN = 2.54, MM_PER_IN = 25.4, PT_PER_IN = 72, PC_PER_IN = 6, Q_PER_MM = 4;\n"
        "  const DEF_FONT_PX = 16, EX_RATIO = 0.5, CAP_RATIO = 0.7, CH_RATIO = 0.5, LH_RATIO = 1.2;\n"
        "  const DEG_PER_RAD = 180 / Math.PI, DEG_PER_GRAD = 0.9, DEG_PER_TURN = 360;\n"
        "  const MAX_F32 = Math.fround(3.4028234663852886e+38);\n"
        "  const _clampF32 = v => { if (v > MAX_F32) return MAX_F32; if (v < -MAX_F32) return -MAX_F32; return Object.is(v, -0) ? 0 : v; };\n"
        "  const _fmtN = v => {\n"
        "    const n = Number(v); if (!Number.isFinite(n)) return '0';\n"
        "    if (Math.abs(n) >= 1e9) return String(Object.is(n, -0) ? 0 : n);\n"
        "    const r = Math.round(n * 1e6) / 1e6;\n"
        "    return String(Object.is(r, -0) ? 0 : r);\n"
        "  };\n"
        "  const _setConst = (ctor, map) => { for (const [k, v] of Object.entries(map)) { Object.defineProperty(ctor, k, { value: v, enumerable: true, configurable: false, writable: false }); if (ctor.prototype) Object.defineProperty(ctor.prototype, k, { value: v, enumerable: true, configurable: false, writable: false }); } };\n"
        "  class SVGUnitTypes {}\n"
        "  _setConst(SVGUnitTypes, { SVG_UNIT_TYPE_UNKNOWN: 0, SVG_UNIT_TYPE_USERSPACEONUSE: 1, SVG_UNIT_TYPE_OBJECTBOUNDINGBOX: 2 });\n"
        "  const LEN_UNITS = { '':1, '%':2, 'em':3, 'ex':4, 'px':5, 'cm':6, 'mm':7, 'in':8, 'pt':9, 'pc':10 };\n"
        "  const LEN_SUFFIX = ['', '', '%', 'em', 'ex', 'px', 'cm', 'mm', 'in', 'pt', 'pc'];\n"
        "  const LEN_RE = /^\\s*([+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?)(%|em|ex|px|cm|mm|in|pt|pc|q|rem|rex|cap|rcap|ch|rch|ic|ric|lh|rlh|vw|vh|vi|vb|vmin|vmax|svw|svh|lvw|lvh|dvw|dvh)?\\s*$/i;\n"
        "  const _parseLen = (s) => {\n"
        "    if (s === null || s === undefined) return null;\n"
        "    const m = String(s).match(LEN_RE);\n"
        "    if (!m) return null;\n"
        "    const val = parseFloat(m[1]);\n"
        "    if (!Number.isFinite(val)) return null;\n"
        "    const uStr = (m[2] || '').toLowerCase();\n"
        "    const uType = Object.prototype.hasOwnProperty.call(LEN_UNITS, uStr) ? LEN_UNITS[uStr] : 0;\n"
        "    return { unitType: uType, unitStr: uStr, val };\n"
        "  };\n"
        "  const _svgViewportDim = (el, axis) => {\n"
        "    if (!el || el.isConnected === false) return { w: 100, h: 100, ref: 100 };\n"
        "    let svg = el;\n"
        "    while (svg && String(svg.localName || '').toLowerCase() !== 'svg') svg = svg.parentElement;\n"
        "    if (!svg) return { w: 100, h: 100, ref: 100 };\n"
        "    const vb = (svg.getAttribute('viewBox') || '').trim().split(/[\\s,]+/).map(Number);\n"
        "    if (vb.length === 4 && vb.every(Number.isFinite) && vb[2] > 0 && vb[3] > 0) return { w: vb[2], h: vb[3] };\n"
        "    const rw = parseFloat(svg.getAttribute('width')), rh = parseFloat(svg.getAttribute('height'));\n"
        "    const br = svg.getBoundingClientRect ? svg.getBoundingClientRect() : { width: 300, height: 150 };\n"
        "    const w = (Number.isFinite(rw) && rw > 0) ? rw : (br.width > 0 ? br.width : 300);\n"
        "    const h = (Number.isFinite(rh) && rh > 0) ? rh : (br.height > 0 ? br.height : 150);\n"
        "    return axis === 'x' ? { w, h, ref: w } : (axis === 'y' ? { w, h, ref: h } : { w, h, ref: Math.hypot(w, h) / Math.SQRT2 });\n"
        "  };\n"
        "  const _elFontPx = (el) => {\n"
        "    if (el && el.isConnected !== false && globalThis.getComputedStyle) {\n"
        "      const fs = parseFloat(globalThis.getComputedStyle(el).fontSize);\n"
        "      if (Number.isFinite(fs) && fs > 0) return fs;\n"
        "    }\n"
        "    return DEF_FONT_PX;\n"
        "  };\n"
        "  const _elLineHeightPx = (el, fs) => {\n"
        "    if (el && el.isConnected !== false && globalThis.getComputedStyle) {\n"
        "      const lh = globalThis.getComputedStyle(el).lineHeight;\n"
        "      const n = parseFloat(lh);\n"
        "      if (Number.isFinite(n) && n > 0 && String(lh).endsWith('px')) return n;\n"
        "    }\n"
        "    return fs * LH_RATIO;\n"
        "  };\n"
        "  const _elIsAhem = (el) => {\n"
        "    if (el && el.isConnected !== false && globalThis.getComputedStyle) {\n"
        "      return String(globalThis.getComputedStyle(el).fontFamily || '').toLowerCase().indexOf('ahem') >= 0;\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _cssUnitFactorPx = (uStr, el) => {\n"
        "    if (uStr === 'q') return PX_PER_IN / (MM_PER_IN * Q_PER_MM);\n"
        "    const rootEl = (globalThis.document && globalThis.document.documentElement) || null;\n"
        "    const isRoot = (uStr === 'rem' || uStr === 'rex' || uStr === 'rcap' || uStr === 'rch' || uStr === 'ric' || uStr === 'rlh');\n"
        "    const refEl = isRoot ? rootEl : el;\n"
        "    const fs = _elFontPx(refEl);\n"
        "    const ahem = _elIsAhem(refEl);\n"
        "    if (uStr === 'rem') return fs;\n"
        "    if (uStr === 'rex') return fs * (ahem ? 0.8 : EX_RATIO);\n"
        "    if (uStr === 'cap' || uStr === 'rcap') return fs * (ahem ? 0.8 : CAP_RATIO);\n"
        "    if (uStr === 'ch' || uStr === 'rch') {\n"
        "      if (refEl && globalThis.getComputedStyle) {\n"
        "        try {\n"
        "          const cs = globalThis.getComputedStyle(refEl);\n"
        "          const rawSt = (refEl.getAttribute && refEl.getAttribute('style')) || '';\n"
        "          const rwM = rawSt.match(/(?:^|;)\\s*writing-mode\\s*:\\s*([^;!]+)/i);\n"
        "          const rtM = rawSt.match(/(?:^|;)\\s*text-orientation\\s*:\\s*([^;!]+)/i);\n"
        "          const inlWm = (rwM ? rwM[1].trim().toLowerCase() : '') || ((refEl.style && refEl.style.getPropertyValue) ? String(refEl.style.getPropertyValue('writing-mode') || '').trim().toLowerCase() : '');\n"
        "          const inlTo = (rtM ? rtM[1].trim().toLowerCase() : '') || ((refEl.style && refEl.style.getPropertyValue) ? String(refEl.style.getPropertyValue('text-orientation') || '').trim().toLowerCase() : '');\n"
        "          const wm = inlWm || String(cs.getPropertyValue('writing-mode') || cs.writingMode || '').trim().toLowerCase();\n"
        "          const to = inlTo || String(cs.getPropertyValue('text-orientation') || cs.textOrientation || '').trim().toLowerCase();\n"
        "          if ((wm === 'vertical-rl' || wm === 'vertical-lr') && to === 'upright') return fs;\n"
        "        } catch(_){}\n"
        "      }\n"
        "      return fs * (ahem ? 1.0 : CH_RATIO);\n"
        "    }\n"
        "    if (uStr === 'ic' || uStr === 'ric') return fs;\n"
        "    if (uStr === 'lh' || uStr === 'rlh') return _elLineHeightPx(refEl, fs);\n"
        "    const vw = (typeof globalThis.innerWidth === 'number' && globalThis.innerWidth > 0) ? globalThis.innerWidth : 800;\n"
        "    const vh = (typeof globalThis.innerHeight === 'number' && globalThis.innerHeight > 0) ? globalThis.innerHeight : 600;\n"
        "    if (uStr === 'vw' || uStr === 'svw' || uStr === 'lvw' || uStr === 'dvw' || uStr === 'vi') return vw / 100;\n"
        "    if (uStr === 'vh' || uStr === 'svh' || uStr === 'lvh' || uStr === 'dvh' || uStr === 'vb') return vh / 100;\n"
        "    if (uStr === 'vmin') return Math.min(vw, vh) / 100;\n"
        "    if (uStr === 'vmax') return Math.max(vw, vh) / 100;\n"
        "    return 1;\n"
        "  };\n"
        "  const _lenToPx = (val, unitType, el, axis, unitStr) => {\n"
        "    if (unitType === 1 || unitType === 5) return val;\n"
        "    if (unitType === 2) {\n"
        "      if (!el || el.isConnected === false) return val;\n"
        "      const vp = _svgViewportDim(el, axis);\n"
        "      const ref = axis === 'x' ? vp.w : (axis === 'y' ? vp.h : Math.hypot(vp.w, vp.h) / Math.SQRT2);\n"
        "      return val * ref / 100;\n"
        "    }\n"
        "    if (unitType === 3) return val * _elFontPx(el);\n"
        "    if (unitType === 4) return val * _elFontPx(el) * (_elIsAhem(el) ? 0.8 : EX_RATIO);\n"
        "    if (unitType === 6) return val * PX_PER_IN / CM_PER_IN;\n"
        "    if (unitType === 7) return val * PX_PER_IN / MM_PER_IN;\n"
        "    if (unitType === 8) return val * PX_PER_IN;\n"
        "    if (unitType === 9) return val * PX_PER_IN / PT_PER_IN;\n"
        "    if (unitType === 10) return val * PX_PER_IN / PC_PER_IN;\n"
        "    if (unitType === 0 && unitStr) return val * _cssUnitFactorPx(unitStr, el);\n"
        "    return val;\n"
        "  };\n"
        "  const _pxToUnit = (px, unitType, el, axis, unitStr) => {\n"
        "    const f = _lenToPx(1, unitType, el, axis, unitStr);\n"
        "    return f === 0 ? 0 : (px / f);\n"
        "  };\n";
    static constexpr std::string_view kSvgTypesPart1b =
        "  class SVGLength {\n"
        "    constructor(cfg){\n"
        "      this._cfg = cfg || null;\n"
        "      this._u = (cfg && cfg.initU !== undefined) ? cfg.initU : 1;\n"
        "      this._uStr = (cfg && cfg.initUStr !== undefined) ? cfg.initUStr : (LEN_SUFFIX[this._u] || '');\n"
        "      this._v = (cfg && cfg.initV) || 0;\n"
        "      this._ro = !!(cfg && cfg.readOnly);\n"
        "      this._ownerList = null;\n"
        "    }\n"
        "    _read(){\n"
        "      if (this._ownerList) this._ownerList._sync();\n"
        "      if (this._cfg && this._cfg.el && this._cfg.attr) {\n"
        "        if (this._ro && globalThis.__gSvg && globalThis.__gSvg._smilEvalAttr) {\n"
        "          const av = globalThis.__gSvg._smilEvalAttr(this._cfg.el, this._cfg.attr);\n"
        "          if (av !== undefined && av !== null) {\n"
        "            const ap = _parseLen(av);\n"
        "            if (ap && !(this._cfg.nonNeg && ap.val < 0)) return ap;\n"
        "          }\n"
        "        }\n"
        "        const raw = this._cfg.el.getAttribute(this._cfg.attr);\n"
        "        const p = _parseLen(raw);\n"
        "        if (p && !(this._cfg.nonNeg && p.val < 0)) return p;\n"
        "        return _parseLen(this._cfg.initialStr || '0') || { unitType: 1, unitStr: '', val: 0 };\n"
        "      }\n"
        "      return { unitType: this._u, unitStr: this._uStr, val: this._v };\n"
        "    }\n"
        "    _write(u, v, uStr){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      if (this._ownerList) this._ownerList._sync();\n"
        "      this._u = u;\n"
        "      this._uStr = (uStr !== undefined) ? uStr : (LEN_SUFFIX[u] || '');\n"
        "      this._v = v;\n"
        "      if (this._ownerList) { this._ownerList._commit(); return; }\n"
        "      if (this._cfg && this._cfg.el && this._cfg.attr) {\n"
        "        this._cfg.el.setAttribute(this._cfg.attr, _fmtN(v) + this._uStr);\n"
        "      }\n"
        "    }\n"
        "    get unitType(){ return this._read().unitType; }\n"
        "    get valueInSpecifiedUnits(){ return this._read().val; }\n"
        "    set valueInSpecifiedUnits(v){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite SVGLength value');\n"
        "      const cur = this._read();\n"
        "      this._write(cur.unitType, n, cur.unitStr);\n"
        "    }\n"
        "    get value(){\n"
        "      const cur = this._read();\n"
        "      const px = _lenToPx(cur.val, cur.unitType, this._cfg && this._cfg.el, this._cfg && this._cfg.axis, cur.unitStr);\n"
        "      return Math.fround(px);\n"
        "    }\n"
        "    set value(v){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite SVGLength value');\n"
        "      const cur = this._read();\n"
        "      const specV = _pxToUnit(n, cur.unitType, this._cfg && this._cfg.el, this._cfg && this._cfg.axis, cur.unitStr);\n"
        "      this._write(cur.unitType, specV, cur.unitStr);\n"
        "    }\n"
        "    get valueAsString(){ const cur = this._read(); return _fmtN(cur.val) + (cur.unitStr !== undefined ? cur.unitStr : (LEN_SUFFIX[cur.unitType] || '')); }\n"
        "    set valueAsString(s){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const p = _parseLen(s);\n"
        "      if (!p) throw new DOMException('Invalid SVGLength value', 'SyntaxError');\n"
        "      this._write(p.unitType, p.val, p.unitStr);\n"
        "    }\n"
        "    newValueSpecifiedUnits(unitType, val){\n"
        "      if (arguments.length < 2) throw new TypeError('newValueSpecifiedUnits requires 2 arguments');\n"
        "      const u = (Number(unitType) >>> 0) & 0xFFFF;\n"
        "      const n = Number(val);\n"
        "      if (!Number.isFinite(n)) throw new TypeError('Non-finite SVGLength value');\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      if (u < 1 || u > 10) throw new DOMException('NotSupportedError', 'NotSupportedError');\n"
        "      this._write(u, n, LEN_SUFFIX[u]);\n"
        "    }\n"
        "    convertToSpecifiedUnits(unitType){\n"
        "      if (arguments.length < 1) throw new TypeError('convertToSpecifiedUnits requires 1 argument');\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const u = (Number(unitType) >>> 0) & 0xFFFF;\n"
        "      if (u < 1 || u > 10) throw new DOMException('NotSupportedError', 'NotSupportedError');\n"
        "      const px = this.value;\n"
        "      const specV = _pxToUnit(px, u, this._cfg && this._cfg.el, this._cfg && this._cfg.axis, LEN_SUFFIX[u]);\n"
        "      this._write(u, specV, LEN_SUFFIX[u]);\n"
        "    }\n"
        "  }\n"
        "  _setConst(SVGLength, { SVG_LENGTHTYPE_UNKNOWN:0, SVG_LENGTHTYPE_NUMBER:1, SVG_LENGTHTYPE_PERCENTAGE:2, SVG_LENGTHTYPE_EMS:3, SVG_LENGTHTYPE_EXS:4, SVG_LENGTHTYPE_PX:5, SVG_LENGTHTYPE_CM:6, SVG_LENGTHTYPE_MM:7, SVG_LENGTHTYPE_IN:8, SVG_LENGTHTYPE_PT:9, SVG_LENGTHTYPE_PC:10 });\n"
        "  const ANG_UNITS = { '':1, 'deg':2, 'rad':3, 'grad':4 };\n"
        "  const ANG_SUFFIX = ['', '', 'deg', 'rad', 'grad'];\n"
        "  const ANG_RE = /^\\s*([+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?)(deg|rad|grad|turn)?\\s*$/i;\n"
        "  const _angToDegRaw = (v, u, uStr) => (uStr === 'turn' ? v * DEG_PER_TURN : (u === 3 ? v * DEG_PER_RAD : (u === 4 ? v * DEG_PER_GRAD : v)));\n"
        "  const _degToAngRaw = (d, u, uStr) => (uStr === 'turn' ? d / DEG_PER_TURN : (u === 3 ? d / DEG_PER_RAD : (u === 4 ? d / DEG_PER_GRAD : d)));\n"
        "  const _angToDeg = (v, u, uStr) => _clampF32(_angToDegRaw(v, u, uStr));\n"
        "  const _degToAng = (d, u, uStr) => _clampF32(_degToAngRaw(d, u, uStr));\n"
        "  class SVGAngle {\n"
        "    constructor(cfg){ this._cfg = cfg || null; this._u = 1; this._uStr = ''; this._v = 0; this._ro = !!(cfg && cfg.readOnly); }\n"
        "    _read(){\n"
        "      if (this._cfg && this._cfg.el && this._cfg.attr) {\n"
        "        const raw = this._cfg.el.getAttribute(this._cfg.attr);\n"
        "        const m = raw ? String(raw).match(ANG_RE) : null;\n"
        "        if (m) {\n"
        "          const us = (m[2] || '').toLowerCase();\n"
        "          const ut = Object.prototype.hasOwnProperty.call(ANG_UNITS, us) ? ANG_UNITS[us] : 0;\n"
        "          return { unitType: ut, unitStr: us, val: _clampF32(parseFloat(m[1])) };\n"
        "        }\n"
        "        return { unitType: 1, unitStr: '', val: 0 };\n"
        "      }\n"
        "      return { unitType: this._u, unitStr: this._uStr, val: this._v };\n"
        "    }\n"
        "    _write(u, v, uStr){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const cv = _clampF32(v);\n"
        "      this._u = u; this._uStr = (uStr !== undefined) ? uStr : (ANG_SUFFIX[u] || ''); this._v = cv;\n"
        "      if (this._cfg && this._cfg.el && this._cfg.attr) this._cfg.el.setAttribute(this._cfg.attr, _fmtN(cv) + this._uStr);\n"
        "    }\n"
        "    get unitType(){ return this._read().unitType; }\n"
        "    get value(){ const r = this._read(); return _angToDeg(r.val, r.unitType, r.unitStr); }\n"
        "    set value(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Invalid angle'); const r = this._read(); this._write(r.unitType, _degToAng(n, r.unitType, r.unitStr), r.unitStr); }\n"
        "    get valueInSpecifiedUnits(){ return this._read().val; }\n"
        "    set valueInSpecifiedUnits(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Invalid angle'); const r = this._read(); this._write(r.unitType, n, r.unitStr); }\n"
        "    get valueAsString(){ const r = this._read(); return _fmtN(r.val) + (r.unitStr !== undefined ? r.unitStr : (ANG_SUFFIX[r.unitType] || '')); }\n"
        "    set valueAsString(s){ const m = String(s).match(ANG_RE); if (!m) throw new DOMException('SyntaxError', 'SyntaxError'); const us = (m[2]||'').toLowerCase(); const ut = Object.prototype.hasOwnProperty.call(ANG_UNITS, us) ? ANG_UNITS[us] : 0; this._write(ut, parseFloat(m[1]), us); }\n"
        "    newValueSpecifiedUnits(u, v){ if (arguments.length < 2) throw new TypeError('Expected 2 arguments'); const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Invalid angle'); const ut = (Number(u)>>>0)&0xFFFF; if (ut<1||ut>4) throw new DOMException('NotSupportedError','NotSupportedError'); this._write(ut, n, ANG_SUFFIX[ut]); }\n"
        "    convertToSpecifiedUnits(u){ if (arguments.length < 1) throw new TypeError('Expected 1 argument'); const ut = (Number(u)>>>0)&0xFFFF; if (ut<1||ut>4) throw new DOMException('NotSupportedError','NotSupportedError'); const r = this._read(); const degRaw = _angToDegRaw(r.val, r.unitType, r.unitStr); this._write(ut, _degToAng(degRaw, ut, ANG_SUFFIX[ut]), ANG_SUFFIX[ut]); }\n"
        "  }\n"
        "  _setConst(SVGAngle, { SVG_ANGLETYPE_UNKNOWN:0, SVG_ANGLETYPE_UNSPECIFIED:1, SVG_ANGLETYPE_DEG:2, SVG_ANGLETYPE_RAD:3, SVG_ANGLETYPE_GRAD:4 });\n"
        "  class SVGNumber {\n"
        "    constructor(v = 0, readOnly = false){ this._v = Number(v) || 0; this._ro = !!readOnly; this._ownerList = null; }\n"
        "    get value(){ if (this._ownerList) this._ownerList._sync(); return this._v; }\n"
        "    set value(v){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const n = Number(v);\n"
        "      if (!Number.isFinite(n) || Math.abs(n) > MAX_F32) throw new TypeError('Non-finite SVGNumber');\n"
        "      if (this._ownerList) this._ownerList._sync();\n"
        "      this._v = n;\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "  }\n"
        "  class SVGPreserveAspectRatio {\n"
        "    constructor(el, readOnly){\n"
        "      this._el = el || null; this._ro = !!readOnly; this._align = 6; this._mos = 1;\n"
        "    }\n"
        "    _read(){\n"
        "      if (!this._el) return { a: this._align, m: this._mos };\n"
        "      const raw = (this._el.getAttribute('preserveAspectRatio') || '').trim();\n"
        "      if (!raw) return { a: 6, m: 1 };\n"
        "      const AM = { none:1, xMinYMin:2, xMidYMin:3, xMaxYMin:4, xMinYMid:5, xMidYMid:6, xMaxYMid:7, xMinYMax:8, xMidYMax:9, xMaxYMax:10 };\n"
        "      const ps = raw.split(/\\s+/);\n"
        "      const a = AM[ps[0]]; if (!a) return { a: 6, m: 1 };\n"
        "      if (ps.length === 1) return { a, m: 1 };\n"
        "      if (ps.length === 2 && (ps[1] === 'meet' || ps[1] === 'slice')) return { a, m: ps[1] === 'slice' ? 2 : 1 };\n"
        "      return { a: 6, m: 1 };\n"
        "    }\n"
        "    _write(a, m){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      const AN = ['','none','xMinYMin','xMidYMin','xMaxYMin','xMinYMid','xMidYMid','xMaxYMid','xMinYMax','xMidYMax','xMaxYMax'];\n"
        "      if (a < 1 || a > 10 || m < 1 || m > 2) throw new DOMException('NotSupportedError','NotSupportedError');\n"
        "      this._align = a; this._mos = m;\n"
        "      if (this._el) this._el.setAttribute('preserveAspectRatio', a === 1 ? 'none' : (AN[a] + (m === 2 ? ' slice' : ' meet')));\n"
        "    }\n"
        "    get align(){ return this._read().a; } set align(v){ const r = this._read(); this._write(v|0, r.m); }\n"
        "    get meetOrSlice(){ return this._read().m; } set meetOrSlice(v){ const r = this._read(); this._write(r.a, v|0); }\n"
        "  }\n"
        "  _setConst(SVGPreserveAspectRatio, { SVG_PRESERVEASPECTRATIO_UNKNOWN:0, SVG_PRESERVEASPECTRATIO_NONE:1, SVG_PRESERVEASPECTRATIO_XMINYMIN:2, SVG_PRESERVEASPECTRATIO_XMIDYMIN:3, SVG_PRESERVEASPECTRATIO_XMAXYMIN:4, SVG_PRESERVEASPECTRATIO_XMINYMID:5, SVG_PRESERVEASPECTRATIO_XMIDYMID:6, SVG_PRESERVEASPECTRATIO_XMAXYMID:7, SVG_PRESERVEASPECTRATIO_XMINYMAX:8, SVG_PRESERVEASPECTRATIO_XMIDYMAX:9, SVG_PRESERVEASPECTRATIO_XMAXYMAX:10, SVG_MEETORSLICE_UNKNOWN:0, SVG_MEETORSLICE_MEET:1, SVG_MEETORSLICE_SLICE:2 });\n"
        "  globalThis.SVGUnitTypes = SVGUnitTypes;\n"
        "  globalThis.SVGLength = SVGLength;\n"
        "  globalThis.SVGAngle = SVGAngle;\n"
        "  globalThis.SVGNumber = SVGNumber;\n"
        "  globalThis.SVGPreserveAspectRatio = SVGPreserveAspectRatio;\n"
        "  globalThis.__gSvg = { SVG_NS, XLINK_NS, _fmtN, _setConst, _parseLen, _lenToPx, _svgViewportDim, _elFontPx, MAX_F32 };\n"
        "})();\n";
    std::string types1_src;
    types1_src.reserve(kSvgTypesPart1a.size() + kSvgTypesPart1b.size());
    types1_src.append(kSvgTypesPart1a);
    types1_src.append(kSvgTypesPart1b);
    eval_boot_script(vm, types1_src, "<gravity-svg-types-1>");

    static constexpr std::string_view kSvgTypesPart2a =
        "(function(){\n"
        "  const G = globalThis.__gSvg;\n"
        "  const DEG2RAD = Math.PI / 180;\n"
        "  const _fmtN = G._fmtN, _setConst = G._setConst;\n"
        "  class SVGTransform {\n"
        "    constructor(){\n"
        "      this._type = 1; this._angle = 0; this._cx = 0; this._cy = 0; this._tx = 0; this._ty = 0; this._sx = 1; this._sy = 1;\n"
        "      this._ownerList = null;\n"
        "      this._matrix = new DOMMatrix();\n"
        "      this._matrix._onMut = () => {\n"
        "        if (this._suppressMut) return;\n"
        "        if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "        this._syncOwner();\n"
        "        this._type = 1; this._angle = 0;\n"
        "        if (this._ownerList) this._ownerList._commit();\n"
        "      };\n"
        "    }\n"
        "    _syncOwner(){ if (this._ownerList) this._ownerList._sync(); }\n"
        "    _setMat2d(a, b, c, d, e, f){\n"
        "      this._suppressMut = true;\n"
        "      const m = this._matrix._m;\n"
        "      m[0]=a; m[1]=b; m[2]=0; m[3]=0; m[4]=c; m[5]=d; m[6]=0; m[7]=0;\n"
        "      m[8]=0; m[9]=0; m[10]=1; m[11]=0; m[12]=e; m[13]=f; m[14]=0; m[15]=1;\n"
        "      this._matrix._is2D = true; this._suppressMut = false;\n"
        "    }\n"
        "    _applyParsed(p){\n"
        "      this._type = p.type; this._angle = p.angle || 0;\n"
        "      this._cx = p.cx || 0; this._cy = p.cy || 0;\n"
        "      this._tx = p.tx || 0; this._ty = p.ty || 0;\n"
        "      this._sx = p.sx !== undefined ? p.sx : 1; this._sy = p.sy !== undefined ? p.sy : 1;\n"
        "      this._setMat2d(p.a, p.b, p.c, p.d, p.e, p.f);\n"
        "    }\n"
        "    _serialize(){\n"
        "      const m = this._matrix;\n"
        "      if (this._type === 2) return 'translate(' + _fmtN(m.e) + ', ' + _fmtN(m.f) + ')';\n"
        "      if (this._type === 3) return 'scale(' + _fmtN(m.a) + ', ' + _fmtN(m.d) + ')';\n"
        "      if (this._type === 4) return (this._cx || this._cy) ? ('rotate(' + _fmtN(this._angle) + ' ' + _fmtN(this._cx) + ' ' + _fmtN(this._cy) + ')') : ('rotate(' + _fmtN(this._angle) + ')');\n"
        "      if (this._type === 5) return 'skewX(' + _fmtN(this._angle) + ')';\n"
        "      if (this._type === 6) return 'skewY(' + _fmtN(this._angle) + ')';\n"
        "      return 'matrix(' + [m.a,m.b,m.c,m.d,m.e,m.f].map(_fmtN).join(' ') + ')';\n"
        "    }\n"
        "    get type(){ this._syncOwner(); return this._type; }\n"
        "    get matrix(){ this._syncOwner(); return this._matrix; }\n"
        "    get angle(){ this._syncOwner(); return this._angle; }\n"
        "    setMatrix(mat){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      this._syncOwner();\n"
        "      const dm = DOMMatrixReadOnly.fromMatrix(mat || {});\n"
        "      this._type = 1; this._angle = 0;\n"
        "      this._setMat2d(dm.a, dm.b, dm.c, dm.d, dm.e, dm.f);\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "    setTranslate(tx, ty){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      this._syncOwner();\n"
        "      const x = Number(tx), y = Number(ty);\n"
        "      this._type = 2; this._angle = 0; this._tx = x; this._ty = y;\n"
        "      this._setMat2d(1, 0, 0, 1, x, y);\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "    setScale(sx, sy){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      this._syncOwner();\n"
        "      const x = Number(sx), y = Number(sy);\n"
        "      this._type = 3; this._angle = 0; this._sx = x; this._sy = y;\n"
        "      this._setMat2d(x, 0, 0, y, 0, 0);\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "    setRotate(angle, cx = 0, cy = 0){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      this._syncOwner();\n"
        "      const a = Number(angle), x = Number(cx), y = Number(cy);\n"
        "      const r = a * DEG2RAD, cs = Math.cos(r), sn = Math.sin(r);\n"
        "      this._type = 4; this._angle = a; this._cx = x; this._cy = y;\n"
        "      this._setMat2d(cs, sn, -sn, cs, x - cs * x + sn * y, y - sn * x - cs * y);\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "    setSkewX(angle){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      this._syncOwner();\n"
        "      const a = Number(angle), r = a * DEG2RAD;\n"
        "      this._type = 5; this._angle = a;\n"
        "      this._setMat2d(1, 0, Math.tan(r), 1, 0, 0);\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "    setSkewY(angle){\n"
        "      if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError');\n"
        "      this._syncOwner();\n"
        "      const a = Number(angle), r = a * DEG2RAD;\n"
        "      this._type = 6; this._angle = a;\n"
        "      this._setMat2d(1, Math.tan(r), 0, 1, 0, 0);\n"
        "      if (this._ownerList) this._ownerList._commit();\n"
        "    }\n"
        "  }\n"
        "  _setConst(SVGTransform, { SVG_TRANSFORM_UNKNOWN:0, SVG_TRANSFORM_MATRIX:1, SVG_TRANSFORM_TRANSLATE:2, SVG_TRANSFORM_SCALE:3, SVG_TRANSFORM_ROTATE:4, SVG_TRANSFORM_SKEWX:5, SVG_TRANSFORM_SKEWY:6 });\n"
        "  const STRICT_NUM_RE = /^[+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?$/i;\n"
        "  const _parseSvgTransformList = (raw) => {\n"
        "    const s = String(raw || '').trim();\n"
        "    if (!s) return [];\n"
        "    const out = [];\n"
        "    let pos = 0;\n"
        "    const isWs = c => (c===' '||c==='\\t'||c==='\\n'||c==='\\r'||c==='\\f');\n"
        "    while (pos < s.length) {\n"
        "      while (pos < s.length && isWs(s[pos])) pos++;\n"
        "      if (pos >= s.length) break;\n"
        "      if (s[pos] === ',') {\n"
        "        if (out.length === 0) return [];\n"
        "        pos++; while (pos < s.length && isWs(s[pos])) pos++;\n"
        "        if (pos >= s.length || s[pos] === ',') return [];\n"
        "      }\n"
        "      const m = s.slice(pos).match(/^([a-zA-Z]+)\\s*\\(([^)]*)\\)/);\n"
        "      if (!m) return [];\n"
        "      pos += m[0].length;\n"
        "      const fn = m[1];\n"
        "      const inner = m[2].trim();\n"
        "      if (!inner || inner.startsWith(',') || inner.endsWith(',') || /,\\s*,/.test(inner)) return [];\n"
        "      const toks = inner.split(/[\\s,]+/);\n"
        "      const ns = [];\n"
        "      for (const tk of toks) { if (!STRICT_NUM_RE.test(tk)) return []; const v = parseFloat(tk); if (!Number.isFinite(v)) return []; ns.push(v); }\n"
        "      if (fn === 'translate' && (ns.length === 1 || ns.length === 2)) {\n"
        "        const tx = ns[0], ty = ns.length === 2 ? ns[1] : 0;\n"
        "        out.push({ type:2, angle:0, tx, ty, a:1, b:0, c:0, d:1, e:tx, f:ty });\n"
        "      } else if (fn === 'scale' && (ns.length === 1 || ns.length === 2)) {\n"
        "        const sx = ns[0], sy = ns.length === 2 ? ns[1] : sx;\n"
        "        out.push({ type:3, angle:0, sx, sy, a:sx, b:0, c:0, d:sy, e:0, f:0 });\n"
        "      } else if (fn === 'rotate' && (ns.length === 1 || ns.length === 3)) {\n"
        "        const a = ns[0], cx = ns.length === 3 ? ns[1] : 0, cy = ns.length === 3 ? ns[2] : 0;\n"
        "        const r = a * DEG2RAD, cs = Math.cos(r), sn = Math.sin(r);\n"
        "        out.push({ type:4, angle:a, cx, cy, a:cs, b:sn, c:-sn, d:cs, e:cx-cs*cx+sn*cy, f:cy-sn*cx-cs*cy });\n"
        "      } else if (fn === 'skewX' && ns.length === 1) {\n"
        "        const a = ns[0]; out.push({ type:5, angle:a, a:1, b:0, c:Math.tan(a*DEG2RAD), d:1, e:0, f:0 });\n"
        "      } else if (fn === 'skewY' && ns.length === 1) {\n"
        "        const a = ns[0]; out.push({ type:6, angle:a, a:1, b:Math.tan(a*DEG2RAD), c:0, d:1, e:0, f:0 });\n"
        "      } else if (fn === 'matrix' && ns.length === 6) {\n"
        "        out.push({ type:1, angle:0, a:ns[0], b:ns[1], c:ns[2], d:ns[3], e:ns[4], f:ns[5] });\n"
        "      } else return [];\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  /* Generic synchronized SVG*List base (SVG 2 §4.3.1 in-place item identity sync + copy-if-attached) */\n"
        "  const _makeSyncListClass = (name, ops) => {\n"
        "    class _SvgList {\n"
        "      constructor(el, attr, readOnly, sep){\n"
        "        this._el = el; this._attr = attr; this._ro = !!readOnly; this._sep = sep || ' ';\n"
        "        this._items = []; this._syncedRaw = Symbol('init');\n"
        "        return new Proxy(this, {\n"
        "          get(t, p){\n"
        "            if (typeof p === 'string' && /^(?:0|[1-9]\\d*)$/.test(p)) {\n"
        "              t._sync(); const idx = Number(p); return idx < t._items.length ? t._items[idx] : undefined;\n"
        "            }\n"
        "            const v = Reflect.get(t, p, t);\n"
        "            return typeof v === 'function' ? v.bind(t) : v;\n"
        "          },\n"
        "          set(t, p, val){\n"
        "            if (typeof p === 'string' && /^(?:0|[1-9]\\d*)$/.test(p)) {\n"
        "              t.replaceItem(val, Number(p)); return true;\n"
        "            }\n"
        "            t[p] = val; return true;\n"
        "          }\n"
        "        });\n"
        "      }\n"
        "      _sync(){\n"
        "        if (!this._el || !this._attr) return;\n"
        "        const raw = this._el.getAttribute(this._attr);\n"
        "        if (raw === this._syncedRaw) return;\n"
        "        this._syncedRaw = raw;\n"
        "        const parsed = ops.parse(raw, this._el, this._sep);\n"
        "        const oldLen = this._items.length, newLen = parsed.length;\n"
        "        if (oldLen > newLen) {\n"
        "          for (let i = newLen; i < oldLen; i++) { const it = this._items[i]; if (it && typeof it === 'object') it._ownerList = null; }\n"
        "          this._items.length = newLen;\n"
        "        }\n"
        "        const keep = Math.min(oldLen, newLen);\n"
        "        for (let i = 0; i < keep; i++) {\n"
        "          if (ops.isPrim) this._items[i] = ops.create(parsed[i], this._el, this._ro);\n"
        "          else ops.update(this._items[i], parsed[i]);\n"
        "        }\n"
        "        for (let i = oldLen; i < newLen; i++) {\n"
        "          const it = ops.create(parsed[i], this._el, this._ro);\n"
        "          if (it && typeof it === 'object') it._ownerList = this;\n"
        "          this._items.push(it);\n"
        "        }\n"
        "      }\n"
        "      _commit(){\n"
        "        if (!this._el || !this._attr) return;\n"
        "        const s = ops.serialize(this._items, this._sep);\n"
        "        this._syncedRaw = s;\n"
        "        this._el.setAttribute(this._attr, s);\n"
        "      }\n"
        "      _prepareItem(item){\n"
        "        if (ops.checkType && !ops.checkType(item)) throw new TypeError('Invalid item for ' + name);\n"
        "        if (ops.adopt) return ops.adopt(item, this);\n"
        "        if (item && typeof item === 'object' && item._ownerList) {\n"
        "          return ops.clone ? ops.clone(item, this._el, this._ro) : item;\n"
        "        }\n"
        "        return item;\n"
        "      }\n"
        "      _chkMut(){ if (this._ro) throw new DOMException('NoModificationAllowedError', 'NoModificationAllowedError'); }\n"
        "      get length(){ this._sync(); return this._items.length; }\n";
    static constexpr std::string_view kSvgTypesPart2b =
        "      get numberOfItems(){ this._sync(); return this._items.length; }\n"
        "      clear(){ this._chkMut(); this._sync(); for (const it of this._items) if (it && typeof it === 'object') it._ownerList = null; this._items.length = 0; this._commit(); }\n"
        "      getItem(i){ if (arguments.length < 1) throw new TypeError('Expected 1 argument'); this._sync(); const idx = i >>> 0; if (idx >= this._items.length) throw new DOMException('IndexSizeError', 'IndexSizeError'); return this._items[idx]; }\n"
        "      initialize(item){ if (arguments.length < 1) throw new TypeError('Expected 1 argument'); this._chkMut(); this._sync(); const adopted = this._prepareItem(item); for (const it of this._items) if (it && typeof it === 'object') it._ownerList = null; this._items = [adopted]; if (adopted && typeof adopted === 'object') { adopted._ownerList = this; if (ops.attach) ops.attach(adopted, this._el, this._ro); } this._commit(); return adopted; }\n"
        "      appendItem(item){ if (arguments.length < 1) throw new TypeError('Expected 1 argument'); this._chkMut(); this._sync(); const adopted = this._prepareItem(item); this._items.push(adopted); if (adopted && typeof adopted === 'object') { adopted._ownerList = this; if (ops.attach) ops.attach(adopted, this._el, this._ro); } this._commit(); return adopted; }\n"
        "      insertItemBefore(item, i){ if (arguments.length < 2) throw new TypeError('Expected 2 arguments'); this._chkMut(); this._sync(); const idx = Math.min(i >>> 0, this._items.length); const adopted = this._prepareItem(item); this._items.splice(idx, 0, adopted); if (adopted && typeof adopted === 'object') { adopted._ownerList = this; if (ops.attach) ops.attach(adopted, this._el, this._ro); } this._commit(); return adopted; }\n"
        "      replaceItem(item, i){ if (arguments.length < 2) throw new TypeError('Expected 2 arguments'); this._chkMut(); this._sync(); const adopted = this._prepareItem(item); const idx = i >>> 0; if (idx >= this._items.length) throw new DOMException('IndexSizeError', 'IndexSizeError'); const old = this._items[idx]; if (old && typeof old === 'object') old._ownerList = null; this._items[idx] = adopted; if (adopted && typeof adopted === 'object') { adopted._ownerList = this; if (ops.attach) ops.attach(adopted, this._el, this._ro); } this._commit(); return adopted; }\n"
        "      removeItem(i){ if (arguments.length < 1) throw new TypeError('Expected 1 argument'); this._chkMut(); this._sync(); const idx = i >>> 0; if (idx >= this._items.length) throw new DOMException('IndexSizeError', 'IndexSizeError'); const [old] = this._items.splice(idx, 1); if (old && typeof old === 'object') old._ownerList = null; this._commit(); return old; }\n"
        "      *[Symbol.iterator](){ this._sync(); for (let i = 0; i < this._items.length; i++) yield this._items[i]; }\n"
        "    }\n"
        "    Object.defineProperty(_SvgList, 'name', { value: name });\n"
        "    return _SvgList;\n"
        "  };\n"
        "  const SVGNumberList = _makeSyncListClass('SVGNumberList', {\n"
        "    checkType: it => it instanceof SVGNumber,\n"
        "    parse: raw => { const s = String(raw||'').trim(); if (!s) return []; const out = []; for (const tk of s.split(/[\\s,]+/)) { if (!STRICT_NUM_RE.test(tk)) return []; const v = parseFloat(tk); if (!Number.isFinite(v)) return []; out.push(v); } return out; },\n"
        "    create: (v, _el, ro) => new SVGNumber(v, ro),\n"
        "    clone: (it, _el, ro) => new SVGNumber(it.value, ro),\n"
        "    update: (it, v) => { it._v = v; },\n"
        "    serialize: arr => arr.map(it => _fmtN(it._v)).join(' ')\n"
        "  });\n"
        "  const SVGLengthList = _makeSyncListClass('SVGLengthList', {\n"
        "    checkType: it => it instanceof SVGLength,\n"
        "    parse: raw => { const s = String(raw||'').trim(); if (!s) return []; const out = []; for (const tok of s.split(/[\\s,]+/)) { const p = G._parseLen(tok); if (!p) return []; out.push(p); } return out; },\n"
        "    create: (p, el, ro) => new SVGLength({ el, readOnly: ro, initU: p.unitType, initUStr: p.unitStr, initV: p.val }),\n"
        "    clone: (it, el, ro) => { const r = it._read(); return new SVGLength({ el, readOnly: ro, initU: r.unitType, initUStr: r.unitStr, initV: r.val }); },\n"
        "    attach: (it, el, ro) => { it._cfg = { el, readOnly: ro }; it._ro = !!ro; },\n"
        "    update: (it, p) => { it._u = p.unitType; it._uStr = p.unitStr; it._v = p.val; },\n"
        "    serialize: arr => arr.map(it => it.valueAsString).join(' ')\n"
        "  });\n"
        "  const _parsePointsStrict = (raw) => {\n"
        "    const s = String(raw || '').trim(); if (!s) return [];\n"
        "    const ns = []; let i = 0, n = s.length;\n"
        "    const isWs = c => (c===' '||c==='\\t'||c==='\\n'||c==='\\r'||c==='\\f');\n"
        "    while (i < n) {\n"
        "      while (i < n && isWs(s[i])) i++;\n"
        "      if (i >= n) break;\n"
        "      if (s[i] === ',') {\n"
        "        if (ns.length === 0) return [];\n"
        "        i++; while (i < n && isWs(s[i])) i++;\n"
        "        if (i >= n) break;\n"
        "      }\n"
        "      const m = s.slice(i).match(/^[+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?/i);\n"
        "      if (!m) return [];\n"
        "      i += m[0].length;\n"
        "      if (i < n && s[i] === '.' && !(i + 1 < n && s[i+1] >= '0' && s[i+1] <= '9')) return [];\n"
        "      const v = parseFloat(m[0]); if (!Number.isFinite(v)) return [];\n"
        "      ns.push(v);\n"
        "    }\n"
        "    const out = []; for (let k = 0; k + 1 < ns.length; k += 2) out.push([ns[k], ns[k+1]]);\n"
        "    return out;\n"
        "  };\n"
        "  const SVGPointList = _makeSyncListClass('SVGPointList', {\n"
        "    checkType: it => it instanceof DOMPoint,\n"
        "    parse: raw => _parsePointsStrict(raw),\n"
        "    create: (pt, _el, ro) => { const p = new SVGPoint(pt[0], pt[1]); p._ro = !!ro; p._onMut = () => { if (p._suppressMut) return; if (p._ownerList) p._ownerList._commit(); }; return p; },\n"
        "    clone: (it, _el, ro) => { const p = new SVGPoint(it.x, it.y); p._ro = !!ro; p._onMut = () => { if (p._suppressMut) return; if (p._ownerList) p._ownerList._commit(); }; return p; },\n"
        "    attach: (p, _el, ro) => { p._ro = !!ro; p._onMut = () => { if (p._suppressMut) return; if (p._ownerList) p._ownerList._commit(); }; },\n"
        "    update: (it, pt) => { it._suppressMut = true; it._x = pt[0]; it._y = pt[1]; it._suppressMut = false; },\n"
        "    serialize: arr => arr.map(it => _fmtN(it._x) + ',' + _fmtN(it._y)).join(' ')\n"
        "  });\n"
        "  const SVGStringList = _makeSyncListClass('SVGStringList', {\n"
        "    isPrim: true,\n"
        "    parse: (raw, _el, sep) => {\n"
        "      if (raw === null || raw === undefined) return [];\n"
        "      if (sep === ',') return String(raw).split(',').map(x => x.trim());\n"
        "      const s = String(raw).trim(); if (!s) return [];\n"
        "      return s.split(/\\s+/);\n"
        "    },\n"
        "    create: v => String(v), update: () => {}, serialize: (arr, sep) => arr.join(sep === ',' ? ',' : ' '), adopt: v => String(v)\n"
        "  });\n"
        "  const SVGTransformList = _makeSyncListClass('SVGTransformList', {\n"
        "    checkType: it => it instanceof SVGTransform,\n"
        "    parse: raw => _parseSvgTransformList(raw),\n"
        "    create: (p, _el, ro) => { const t = new SVGTransform(); t._ro = !!ro; t._applyParsed(p); return t; },\n"
        "    clone: (it, _el, ro) => { const t = new SVGTransform(); t._ro = !!ro; t._type = it._type; t._angle = it._angle; t._cx = it._cx; t._cy = it._cy; t._tx = it._tx; t._ty = it._ty; t._sx = it._sx; t._sy = it._sy; t._setMat2d(it._matrix.a, it._matrix.b, it._matrix.c, it._matrix.d, it._matrix.e, it._matrix.f); return t; },\n"
        "    attach: (t, _el, ro) => { t._ro = !!ro; },\n"
        "    update: (it, p) => { it._applyParsed(p); },\n"
        "    serialize: arr => arr.map(it => it._serialize()).join(' ')\n"
        "  });\n"
        "  SVGTransformList.prototype.createSVGTransformFromMatrix = function(mat){ const t = new SVGTransform(); t.setMatrix(mat); return t; };\n"
        "  SVGTransformList.prototype.consolidate = function(){\n"
        "    this._chkMut(); this._sync();\n"
        "    if (this._items.length === 0) return null;\n"
        "    if (this._items.length === 1) { const only = this._items[0]; only.setMatrix(only._matrix); return only; }\n"
        "    const acc = new DOMMatrix();\n"
        "    for (const it of this._items) acc.multiplySelf(it._matrix);\n"
        "    const res = new SVGTransform(); res.setMatrix(acc);\n"
        "    return this.initialize(res);\n"
        "  };\n"
        "  class SVGAnimatedLength { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  class SVGAnimatedLengthList { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  class SVGAnimatedNumber {\n"
        "    constructor(rd, wr, ard){ this._rd=rd; this._wr=wr; this._ard=ard; }\n"
        "    get baseVal(){ return this._rd(); }\n"
        "    set baseVal(v){ const n=Number(v); if(!Number.isFinite(n)) throw new TypeError('Non-finite'); this._wr(n); }\n"
        "    get animVal(){ return this._ard ? this._ard() : this._rd(); }\n"
        "  }\n"
        "  class SVGAnimatedNumberList { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  class SVGAnimatedInteger {\n"
        "    constructor(rd, wr, ard){ this._rd=rd; this._wr=wr; this._ard=ard; }\n"
        "    get baseVal(){ return this._rd()|0; }\n"
        "    set baseVal(v){ this._wr(v|0); }\n"
        "    get animVal(){ return (this._ard ? this._ard() : this._rd())|0; }\n"
        "  }\n"
        "  class SVGAnimatedBoolean {\n"
        "    constructor(rd, wr, ard){ this._rd=rd; this._wr=wr; this._ard=ard; }\n"
        "    get baseVal(){ return !!this._rd(); }\n"
        "    set baseVal(v){ this._wr(!!v); }\n"
        "    get animVal(){ return !!(this._ard ? this._ard() : this._rd()); }\n"
        "  }\n"
        "  class SVGAnimatedString {\n"
        "    constructor(rd, wr, ard){ this._rd=rd; this._wr=wr; this._ard=ard; }\n"
        "    get baseVal(){ return String(this._rd()||''); }\n"
        "    set baseVal(v){ this._wr(String(v)); }\n"
        "    get animVal(){ return String((this._ard ? this._ard() : this._rd())||''); }\n"
        "  }\n"
        "  class SVGAnimatedEnumeration {\n"
        "    constructor(rd, wr, ard){ this._rd=rd; this._wr=wr; this._ard=ard; }\n"
        "    get baseVal(){ return this._rd(); }\n"
        "    set baseVal(v){ this._wr(v>>>0); }\n"
        "    get animVal(){ return this._ard ? this._ard() : this._rd(); }\n"
        "  }\n"
        "  class SVGAnimatedRect { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  class SVGAnimatedAngle { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  class SVGAnimatedPreserveAspectRatio { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  class SVGAnimatedTransformList { constructor(b, a){ this._b=b; this._a=a; } get baseVal(){ return this._b; } get animVal(){ return this._a; } }\n"
        "  Object.assign(globalThis, { SVGTransform, SVGNumberList, SVGLengthList, SVGPointList, SVGStringList, SVGTransformList,\n"
        "    SVGAnimatedLength, SVGAnimatedLengthList, SVGAnimatedNumber, SVGAnimatedNumberList, SVGAnimatedInteger,\n"
        "    SVGAnimatedBoolean, SVGAnimatedString, SVGAnimatedEnumeration, SVGAnimatedRect, SVGAnimatedAngle,\n"
        "    SVGAnimatedPreserveAspectRatio, SVGAnimatedTransformList });\n"
        "  G._parseSvgTransformList = _parseSvgTransformList;\n"
        "  G._parsePointsStrict = _parsePointsStrict;\n"
        "})();\n";
    std::string types2_src;
    types2_src.reserve(kSvgTypesPart2a.size() + kSvgTypesPart2b.size());
    types2_src.append(kSvgTypesPart2a);
    types2_src.append(kSvgTypesPart2b);
    eval_boot_script(vm, types2_src, "<gravity-svg-types-2>");
}

/* SVG 2 Path Parser, Geometry Engine (SVG 2 §9) & pointer-events Hit-Testing (SVG 2 §15.4) */
static void install_svg_geom_hittest_post_boot(QuickJsVmState* vm) {
    static constexpr std::string_view kSvgPathGeomJs0 =
        "(function(){\n"
        "  const G = globalThis.__gSvg;\n"
        "  const PI = Math.PI, TAU = Math.PI * 2, EPS = 1e-9, DEG2RAD = Math.PI / 180;\n"
        "  /* 5-point Gauss-Legendre quadrature nodes and weights on [0, 1] */\n"
        "  const GL_T = [0.04691007703066802, 0.23076534494715845, 0.5, 0.7692346550528415, 0.9530899229693319];\n"
        "  const GL_W = [0.11846344252809454, 0.23931433524968324, 0.28444444444444444, 0.23931433524968324, 0.11846344252809454];\n"
        "  const FLAT_SUBDIV = 24;\n"
        "  const _arcEndpointToCenter = (x1, y1, rxIn, ryIn, phiDeg, fA, fS, x2, y2) => {\n"
        "    let rx = Math.abs(rxIn), ry = Math.abs(ryIn);\n"
        "    if (rx < EPS || ry < EPS || (Math.abs(x1 - x2) < EPS && Math.abs(y1 - y2) < EPS)) return null;\n"
        "    const phi = phiDeg * DEG2RAD, cp = Math.cos(phi), sp = Math.sin(phi);\n"
        "    const dx2 = (x1 - x2) * 0.5, dy2 = (y1 - y2) * 0.5;\n"
        "    const x1p = cp * dx2 + sp * dy2, y1p = -sp * dx2 + cp * dy2;\n"
        "    let rx2 = rx * rx, ry2 = ry * ry, x1p2 = x1p * x1p, y1p2 = y1p * y1p;\n"
        "    const lam = x1p2 / rx2 + y1p2 / ry2;\n"
        "    if (lam > 1) { const s = Math.sqrt(lam); rx *= s; ry *= s; rx2 = rx * rx; ry2 = ry * ry; }\n"
        "    const num = Math.max(0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);\n"
        "    const den = rx2 * y1p2 + ry2 * x1p2;\n"
        "    const coef = (fA === fS ? -1 : 1) * (den > EPS ? Math.sqrt(num / den) : 0);\n"
        "    const cxp = coef * (rx * y1p / ry), cyp = coef * (-ry * x1p / rx);\n"
        "    const cx = cp * cxp - sp * cyp + (x1 + x2) * 0.5;\n"
        "    const cy = sp * cxp + cp * cyp + (y1 + y2) * 0.5;\n"
        "    const ang = (ux, uy, vx, vy) => {\n"
        "      const n = Math.hypot(ux, uy) * Math.hypot(vx, vy);\n"
        "      if (n < EPS) return 0;\n"
        "      const c = Math.max(-1, Math.min(1, (ux * vx + uy * vy) / n));\n"
        "      return (ux * vy - uy * vx < 0 ? -1 : 1) * Math.acos(c);\n"
        "    };\n"
        "    const ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry;\n"
        "    const vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;\n"
        "    const theta1 = ang(1, 0, ux, uy);\n"
        "    let dtheta = ang(ux, uy, vx, vy);\n"
        "    if (!fS && dtheta > 0) dtheta -= TAU;\n"
        "    if (fS && dtheta < 0) dtheta += TAU;\n"
        "    return { cx, cy, rx, ry, phi, cp, sp, theta1, dtheta };\n"
        "  };\n"
        "  const _evalSeg = (seg, t) => {\n"
        "    if (seg.k === 'L') return [seg.x0 + (seg.x1 - seg.x0) * t, seg.y0 + (seg.y1 - seg.y0) * t];\n"
        "    if (seg.k === 'Q') {\n"
        "      const mt = 1 - t;\n"
        "      const rx = (seg.x0 === seg.cx && seg.x0 === seg.x1) ? seg.x0 : (mt*mt*seg.x0 + 2*mt*t*seg.cx + t*t*seg.x1);\n"
        "      const ry = (seg.y0 === seg.cy && seg.y0 === seg.y1) ? seg.y0 : (mt*mt*seg.y0 + 2*mt*t*seg.cy + t*t*seg.y1);\n"
        "      return [rx, ry];\n"
        "    }\n"
        "    if (seg.k === 'C') {\n"
        "      const mt = 1 - t, mt2 = mt * mt, t2 = t * t;\n"
        "      const rx = (seg.x0 === seg.c1x && seg.x0 === seg.c2x && seg.x0 === seg.x1) ? seg.x0 : (mt2*mt*seg.x0 + 3*mt2*t*seg.c1x + 3*mt*t2*seg.c2x + t2*t*seg.x1);\n"
        "      const ry = (seg.y0 === seg.c1y && seg.y0 === seg.c2y && seg.y0 === seg.y1) ? seg.y0 : (mt2*mt*seg.y0 + 3*mt2*t*seg.c1y + 3*mt*t2*seg.c2y + t2*t*seg.y1);\n"
        "      return [rx, ry];\n"
        "    }\n"
        "    const a = seg.a, th = a.theta1 + a.dtheta * t, ct = Math.cos(th), st = Math.sin(th);\n"
        "    return [a.cx + a.cp * a.rx * ct - a.sp * a.ry * st, a.cy + a.sp * a.rx * ct + a.cp * a.ry * st];\n"
        "  };\n"
        "  const _segSpeed = (seg, t) => {\n"
        "    if (seg.k === 'L') return Math.hypot(seg.x1 - seg.x0, seg.y1 - seg.y0);\n"
        "    if (seg.k === 'Q') {\n"
        "      const dx = 2*(1-t)*(seg.cx - seg.x0) + 2*t*(seg.x1 - seg.cx);\n"
        "      const dy = 2*(1-t)*(seg.cy - seg.y0) + 2*t*(seg.y1 - seg.cy);\n"
        "      return Math.hypot(dx, dy);\n"
        "    }\n"
        "    if (seg.k === 'C') {\n"
        "      const mt = 1 - t;\n"
        "      const dx = 3*mt*mt*(seg.c1x - seg.x0) + 6*mt*t*(seg.c2x - seg.c1x) + 3*t*t*(seg.x1 - seg.c2x);\n"
        "      const dy = 3*mt*mt*(seg.c1y - seg.y0) + 6*mt*t*(seg.c2y - seg.c1y) + 3*t*t*(seg.y1 - seg.c2y);\n"
        "      return Math.hypot(dx, dy);\n"
        "    }\n"
        "    const a = seg.a, th = a.theta1 + a.dtheta * t, ct = Math.cos(th), st = Math.sin(th);\n"
        "    const dx = (-a.cp * a.rx * st - a.sp * a.ry * ct) * a.dtheta;\n"
        "    const dy = (-a.sp * a.rx * st + a.cp * a.ry * ct) * a.dtheta;\n"
        "    return Math.hypot(dx, dy);\n"
        "  };\n"
        "  const _segLenRange = (seg, t0, t1) => {\n"
        "    if (seg.k === 'L') return Math.hypot(seg.x1 - seg.x0, seg.y1 - seg.y0) * (t1 - t0);\n"
        "    const steps = (seg.k === 'A') ? 8 : 4, h = (t1 - t0) / steps;\n"
        "    let sum = 0;\n"
        "    for (let s = 0; s < steps; s++) {\n"
        "      const a = t0 + s * h;\n"
        "      for (let i = 0; i < 5; i++) sum += GL_W[i] * _segSpeed(seg, a + h * GL_T[i]);\n"
        "    }\n"
        "    return sum * h;\n"
        "  };\n"
        "  const _segLen = (seg) => { if (seg._len === undefined) seg._len = _segLenRange(seg, 0, 1); return seg._len; };\n"
        "  const _parsePathData = (d) => {\n"
        "    const s = String(d || ''); const n = s.length; let i = 0;\n"
        "    const isWs = c => (c===' '||c==='\\t'||c==='\\n'||c==='\\r'||c==='\\f');\n"
        "    const skipWs = () => { while (i < n && isWs(s[i])) i++; };\n"
        "    const skipSep = () => { skipWs(); if (i < n && s[i] === ',') { i++; skipWs(); } };\n"
        "    const readNum = (firstAfterCmd) => {\n"
        "      if (firstAfterCmd) skipWs(); else skipSep();\n"
        "      const m = s.slice(i).match(/^[+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?/i);\n"
        "      if (!m) return null;\n"
        "      const end = i + m[0].length;\n"
        "      /* Reject trailing decimal point with no fractional digits (SVG 2 Path Data BNF) */\n"
        "      if (end < n && s[end] === '.' && m[0].indexOf('.') < 0 && m[0].toLowerCase().indexOf('e') < 0 &&\n"
        "          !(end + 1 < n && s[end + 1] >= '0' && s[end + 1] <= '9')) return null;\n"
        "      i = end;\n"
        "      const v = parseFloat(m[0]); return Number.isFinite(v) ? v : null;\n"
        "    };\n"
        "    const readFlag = () => {\n"
        "      skipSep();\n"
        "      if (i < n && (s[i] === '0' || s[i] === '1')) { const v = s[i] === '1' ? 1 : 0; i++; return v; }\n"
        "      return null;\n"
        "    };\n"
        "    const segs = [], subpaths = [], rawSegs = [];\n"
        "    let curSub = null, cx = 0, cy = 0, sx = 0, sy = 0, pcx = 0, pcy = 0, prevCmd = '', cmd = '', firstCmd = true, isRepeat = false;\n"
        "    const pushSeg = (seg, rawIdx) => { seg.rawIdx = rawIdx; segs.push(seg); if (curSub) curSub.segs.push(seg); };\n"
        "    while (i < n) {\n"
        "      skipWs(); if (i >= n) break;\n"
        "      const ch = s[i];\n"
        "      if (/[a-zA-Z]/.test(ch)) { cmd = ch; i++; isRepeat = false; }\n"
        "      else {\n"
        "        if (!cmd) break;\n"
        "        isRepeat = true;\n"
        "      }\n"
        "      if (firstCmd) {\n"
        "        if (cmd !== 'M' && cmd !== 'm') break;\n"
        "        firstCmd = false;\n"
        "      }\n"
        "      const rel = (cmd >= 'a' && cmd <= 'z'), uc = cmd.toUpperCase();\n"
        "      const firstArg = !isRepeat;\n"
        "      if (uc === 'M') {\n"
        "        const x = readNum(firstArg), y = readNum(false); if (x === null || y === null) break;\n"
        "        rawSegs.push({ type: cmd, values: [x, y], segIdx: -1 });\n"
        "        cx = rel ? cx + x : x; cy = rel ? cy + y : y; sx = cx; sy = cy; pcx = cx; pcy = cy;\n"
        "        curSub = { sx, sy, segs: [], closed: false }; subpaths.push(curSub);\n"
        "        prevCmd = cmd; cmd = rel ? 'l' : 'L';\n"
        "      } else if (uc === 'Z') {\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: 'Z', values: [], segIdx: segs.length });\n"
        "        if (curSub) { pushSeg({ k:'L', x0:cx, y0:cy, x1:sx, y1:sy }, rIdx); curSub.closed = true; }\n"
        "        cx = sx; cy = sy; pcx = cx; pcy = cy; prevCmd = cmd; cmd = '';\n"
        "      } else if (uc === 'L') {\n"
        "        const x = readNum(firstArg), y = readNum(false); if (x === null || y === null) break;\n"
        "        const rIdx = rawSegs.length;\n";
    static constexpr std::string_view kSvgPathGeomJs0_p2 =
        "        rawSegs.push({ type: cmd, values: [x, y], segIdx: segs.length });\n"
        "        const nx = rel ? cx + x : x, ny = rel ? cy + y : y;\n"
        "        pushSeg({ k:'L', x0:cx, y0:cy, x1:nx, y1:ny }, rIdx); cx = nx; cy = ny; pcx = cx; pcy = cy; prevCmd = cmd;\n"
        "      } else if (uc === 'H') {\n"
        "        const x = readNum(firstArg); if (x === null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [x], segIdx: segs.length });\n"
        "        const nx = rel ? cx + x : x;\n"
        "        pushSeg({ k:'L', x0:cx, y0:cy, x1:nx, y1:cy }, rIdx); cx = nx; pcx = cx; pcy = cy; prevCmd = cmd;\n"
        "      } else if (uc === 'V') {\n"
        "        const y = readNum(firstArg); if (y === null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [y], segIdx: segs.length });\n"
        "        const ny = rel ? cy + y : y;\n"
        "        pushSeg({ k:'L', x0:cx, y0:cy, x1:cx, y1:ny }, rIdx); cy = ny; pcx = cx; pcy = cy; prevCmd = cmd;\n"
        "      } else if (uc === 'C') {\n"
        "        const x1=readNum(firstArg), y1=readNum(false), x2=readNum(false), y2=readNum(false), x=readNum(false), y=readNum(false);\n"
        "        if (x1===null||y1===null||x2===null||y2===null||x===null||y===null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [x1, y1, x2, y2, x, y], segIdx: segs.length });\n"
        "        const c1x=rel?cx+x1:x1, c1y=rel?cy+y1:y1, c2x=rel?cx+x2:x2, c2y=rel?cy+y2:y2, nx=rel?cx+x:x, ny=rel?cy+y:y;\n"
        "        pushSeg({ k:'C', x0:cx, y0:cy, c1x, c1y, c2x, c2y, x1:nx, y1:ny }, rIdx);\n"
        "        pcx = c2x; pcy = c2y; cx = nx; cy = ny; prevCmd = cmd;\n"
        "      } else if (uc === 'S') {\n"
        "        const x2=readNum(firstArg), y2=readNum(false), x=readNum(false), y=readNum(false);\n"
        "        if (x2===null||y2===null||x===null||y===null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [x2, y2, x, y], segIdx: segs.length });\n"
        "        const pU = prevCmd.toUpperCase();\n"
        "        const c1x = (pU==='C'||pU==='S') ? 2*cx - pcx : cx, c1y = (pU==='C'||pU==='S') ? 2*cy - pcy : cy;\n"
        "        const c2x=rel?cx+x2:x2, c2y=rel?cy+y2:y2, nx=rel?cx+x:x, ny=rel?cy+y:y;\n"
        "        pushSeg({ k:'C', x0:cx, y0:cy, c1x, c1y, c2x, c2y, x1:nx, y1:ny }, rIdx);\n"
        "        pcx = c2x; pcy = c2y; cx = nx; cy = ny; prevCmd = cmd;\n"
        "      } else if (uc === 'Q') {\n"
        "        const x1=readNum(firstArg), y1=readNum(false), x=readNum(false), y=readNum(false);\n"
        "        if (x1===null||y1===null||x===null||y===null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [x1, y1, x, y], segIdx: segs.length });\n"
        "        const qx=rel?cx+x1:x1, qy=rel?cy+y1:y1, nx=rel?cx+x:x, ny=rel?cy+y:y;\n"
        "        pushSeg({ k:'Q', x0:cx, y0:cy, cx:qx, cy:qy, x1:nx, y1:ny }, rIdx);\n"
        "        pcx = qx; pcy = qy; cx = nx; cy = ny; prevCmd = cmd;\n"
        "      } else if (uc === 'T') {\n"
        "        const x=readNum(firstArg), y=readNum(false); if (x===null||y===null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [x, y], segIdx: segs.length });\n"
        "        const pU = prevCmd.toUpperCase();\n"
        "        const qx = (pU==='Q'||pU==='T') ? 2*cx - pcx : cx, qy = (pU==='Q'||pU==='T') ? 2*cy - pcy : cy;\n"
        "        const nx=rel?cx+x:x, ny=rel?cy+y:y;\n"
        "        pushSeg({ k:'Q', x0:cx, y0:cy, cx:qx, cy:qy, x1:nx, y1:ny }, rIdx);\n"
        "        pcx = qx; pcy = qy; cx = nx; cy = ny; prevCmd = cmd;\n"
        "      } else if (uc === 'A') {\n"
        "        const rx=readNum(firstArg), ry=readNum(false), rot=readNum(false), fA=readFlag(), fS=readFlag(), x=readNum(false), y=readNum(false);\n"
        "        if (rx===null||ry===null||rot===null||fA===null||fS===null||x===null||y===null) break;\n"
        "        const rIdx = rawSegs.length;\n"
        "        rawSegs.push({ type: cmd, values: [rx, ry, rot, fA, fS, x, y], segIdx: segs.length });\n"
        "        const nx=rel?cx+x:x, ny=rel?cy+y:y;\n"
        "        const arc = _arcEndpointToCenter(cx, cy, rx, ry, rot, fA, fS, nx, ny);\n"
        "        if (arc) pushSeg({ k:'A', x0:cx, y0:cy, x1:nx, y1:ny, a:arc }, rIdx);\n"
        "        else pushSeg({ k:'L', x0:cx, y0:cy, x1:nx, y1:ny }, rIdx);\n"
        "        cx = nx; cy = ny; pcx = cx; pcy = cy; prevCmd = cmd;\n"
        "      } else break;\n"
        "      skipWs();\n"
        "    }\n"
        "    return { segs, subpaths, rawSegs };\n"
        "  };\n"
        "  const _arcToCubics = (arc) => {\n"
        "    const nSeg = Math.max(1, Math.ceil(Math.abs(arc.dtheta) / (PI * 0.5)));\n"
        "    const dt = arc.dtheta / nSeg;\n"
        "    const alpha = (4 / 3) * Math.tan(dt * 0.25);\n"
        "    const out = [];\n"
        "    const mapPt = (x, y) => [arc.cx + arc.cp * arc.rx * x - arc.sp * arc.ry * y, arc.cy + arc.sp * arc.rx * x + arc.cp * arc.ry * y];\n"
        "    for (let k = 0; k < nSeg; k++) {\n"
        "      const t0 = arc.theta1 + k * dt, t1 = t0 + dt;\n"
        "      const c0 = Math.cos(t0), s0 = Math.sin(t0), c1 = Math.cos(t1), s1 = Math.sin(t1);\n"
        "      const p1 = mapPt(c0 - alpha * s0, s0 + alpha * c0);\n"
        "      const p2 = mapPt(c1 + alpha * s1, s1 - alpha * c1);\n"
        "      const p3 = mapPt(c1, s1);\n"
        "      out.push({ type: 'C', values: [p1[0], p1[1], p2[0], p2[1], p3[0], p3[1]] });\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _normalizePathData = (parsed) => {\n"
        "    const out = [];\n"
        "    let cx = 0, cy = 0, sx = 0, sy = 0;\n"
        "    for (const rs of parsed.rawSegs) {\n"
        "      const t = rs.type;\n"
        "      if (t === 'M' || t === 'm') {\n"
        "        const nx = (t === 'm') ? cx + rs.values[0] : rs.values[0];\n"
        "        const ny = (t === 'm') ? cy + rs.values[1] : rs.values[1];\n"
        "        out.push({ type: 'M', values: [nx, ny] });\n"
        "        cx = nx; cy = ny; sx = nx; sy = ny;\n"
        "      } else if (t === 'Z' || t === 'z') {\n"
        "        out.push({ type: 'Z', values: [] }); cx = sx; cy = sy;\n"
        "      } else {\n"
        "        const seg = parsed.segs[rs.segIdx];\n"
        "        if (!seg) continue;\n"
        "        if (seg.k === 'L') { out.push({ type: 'L', values: [seg.x1, seg.y1] }); cx = seg.x1; cy = seg.y1; }\n"
        "        else if (seg.k === 'C') { out.push({ type: 'C', values: [seg.c1x, seg.c1y, seg.c2x, seg.c2y, seg.x1, seg.y1] }); cx = seg.x1; cy = seg.y1; }\n"
        "        else if (seg.k === 'Q') {\n"
        "          const c1x = seg.x0 + (2 / 3) * (seg.cx - seg.x0), c1y = seg.y0 + (2 / 3) * (seg.cy - seg.y0);\n"
        "          const c2x = seg.x1 + (2 / 3) * (seg.cx - seg.x1), c2y = seg.y1 + (2 / 3) * (seg.cy - seg.y1);\n"
        "          out.push({ type: 'C', values: [c1x, c1y, c2x, c2y, seg.x1, seg.y1] }); cx = seg.x1; cy = seg.y1;\n"
        "        } else if (seg.k === 'A') {\n"
        "          for (const cseg of _arcToCubics(seg.a)) out.push(cseg);\n"
        "          cx = seg.x1; cy = seg.y1;\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _attrLenPx = (el, attr, axis, def = 0) => {\n"
        "    const raw = el.getAttribute ? el.getAttribute(attr) : null;\n"
        "    const p = G._parseLen(raw);\n"
        "    return p ? G._lenToPx(p.val, p.unitType, el, axis, p.unitStr) : def;\n"
        "  };\n"
        "  const _readCssD = (el) => {\n"
        "    let raw = '';\n"
        "    if (el && el.style && el.style.getPropertyValue) raw = String(el.style.getPropertyValue('d') || '').trim();\n"
        "    if (!raw && el && globalThis.getComputedStyle) {\n"
        "      try { raw = String(globalThis.getComputedStyle(el).getPropertyValue('d') || '').trim(); } catch(_){}\n"
        "    }\n"
        "    if (raw && raw !== 'none') {\n"
        "      const m = raw.match(/^path\\s*\\(\\s*(['\"])([\\s\\S]*)\\1\\s*\\)$/i);\n"
        "      if (m) return m[2];\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _shapeToPath = (el) => {\n"
        "    const t = String(el.localName || '').toLowerCase();\n";
    static constexpr std::string_view kSvgPathGeomJs1 =
        "    if (t === 'path') { const cd = _readCssD(el); return _parsePathData(cd !== null ? cd : (el.getAttribute('d') || '')); }\n"
        "    if (t === 'rect') {\n"
        "      const x = _attrLenPx(el,'x','x',0), y = _attrLenPx(el,'y','y',0);\n"
        "      const w = _attrLenPx(el,'width','x',0), h = _attrLenPx(el,'height','y',0);\n"
        "      if (w <= 0 || h <= 0) return { segs: [], subpaths: [] };\n"
        "      const rawRx = G._parseLen(el.getAttribute('rx')), rawRy = G._parseLen(el.getAttribute('ry'));\n"
        "      let rx = rawRx && rawRx.val >= 0 ? G._lenToPx(rawRx.val, rawRx.unitType, el, 'x') : -1;\n"
        "      let ry = rawRy && rawRy.val >= 0 ? G._lenToPx(rawRy.val, rawRy.unitType, el, 'y') : -1;\n"
        "      if (rx < 0 && ry < 0) { rx = 0; ry = 0; } else if (rx < 0) rx = ry; else if (ry < 0) ry = rx;\n"
        "      rx = Math.min(rx, w * 0.5); ry = Math.min(ry, h * 0.5);\n"
        "      if (rx <= EPS || ry <= EPS) return _parsePathData(`M${x} ${y}H${x+w}V${y+h}H${x}Z`);\n"
        "      return _parsePathData(`M${x+rx} ${y}H${x+w-rx}A${rx} ${ry} 0 0 1 ${x+w} ${y+ry}V${y+h-ry}A${rx} ${ry} 0 0 1 ${x+w-rx} ${y+h}H${x+rx}A${rx} ${ry} 0 0 1 ${x} ${y+h-ry}V${y+ry}A${rx} ${ry} 0 0 1 ${x+rx} ${y}Z`);\n"
        "    }\n"
        "    if (t === 'circle') {\n"
        "      const cx = _attrLenPx(el,'cx','x',0), cy = _attrLenPx(el,'cy','y',0), r = _attrLenPx(el,'r','xy',0);\n"
        "      if (r <= 0) return { segs: [], subpaths: [] };\n"
        "      return _parsePathData(`M${cx+r} ${cy}A${r} ${r} 0 1 1 ${cx-r} ${cy}A${r} ${r} 0 1 1 ${cx+r} ${cy}Z`);\n"
        "    }\n"
        "    if (t === 'ellipse') {\n"
        "      const cx = _attrLenPx(el,'cx','x',0), cy = _attrLenPx(el,'cy','y',0);\n"
        "      const rx = _attrLenPx(el,'rx','x',0), ry = _attrLenPx(el,'ry','y',0);\n"
        "      if (rx <= 0 || ry <= 0) return { segs: [], subpaths: [] };\n"
        "      return _parsePathData(`M${cx+rx} ${cy}A${rx} ${ry} 0 1 1 ${cx-rx} ${cy}A${rx} ${ry} 0 1 1 ${cx+rx} ${cy}Z`);\n"
        "    }\n"
        "    if (t === 'line') {\n"
        "      const x1=_attrLenPx(el,'x1','x',0), y1=_attrLenPx(el,'y1','y',0), x2=_attrLenPx(el,'x2','x',0), y2=_attrLenPx(el,'y2','y',0);\n"
        "      return _parsePathData(`M${x1} ${y1}L${x2} ${y2}`);\n"
        "    }\n"
        "    if (t === 'polyline' || t === 'polygon') {\n"
        "      const pts = G._parsePointsStrict ? G._parsePointsStrict(el.getAttribute('points') || '') : [];\n"
        "      if (pts.length === 0) return { segs: [], subpaths: [], rawSegs: [] };\n"
        "      let d = `M${pts[0][0]} ${pts[0][1]}`;\n"
        "      for (let k = 1; k < pts.length; k++) d += `L${pts[k][0]} ${pts[k][1]}`;\n"
        "      if (t === 'polygon') d += 'Z';\n"
        "      return _parsePathData(d);\n"
        "    }\n"
        "    return { segs: [], subpaths: [] };\n"
        "  };\n"
        "  const _flattenSubpath = (sub) => {\n"
        "    const pts = [[sub.sx, sub.sy]];\n"
        "    for (const seg of sub.segs) {\n"
        "      if (seg.k === 'L') { pts.push([seg.x1, seg.y1]); }\n"
        "      else {\n"
        "        for (let k = 1; k <= FLAT_SUBDIV; k++) pts.push(_evalSeg(seg, k / FLAT_SUBDIV));\n"
        "      }\n"
        "    }\n"
        "    return pts;\n"
        "  };\n"
        "  const _pointInFill = (path, x, y, evenOdd) => {\n"
        "    let wind = 0, cross = 0;\n"
        "    for (const sub of path.subpaths) {\n"
        "      const pts = _flattenSubpath(sub);\n"
        "      if (pts.length < 2) continue;\n"
        "      if (Math.hypot(pts[pts.length-1][0]-pts[0][0], pts[pts.length-1][1]-pts[0][1]) > EPS) pts.push(pts[0]);\n"
        "      for (let i = 0; i + 1 < pts.length; i++) {\n"
        "        const x0 = pts[i][0], y0 = pts[i][1], x1 = pts[i+1][0], y1 = pts[i+1][1];\n"
        "        const dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;\n"
        "        const t = l2 > EPS ? Math.max(0, Math.min(1, ((x - x0) * dx + (y - y0) * dy) / l2)) : 0;\n"
        "        const px = x0 + t * dx, py = y0 + t * dy;\n"
        "        if ((x - px) * (x - px) + (y - py) * (y - py) <= 1e-10) return true;\n"
        "        if (y0 <= y) {\n"
        "          if (y1 > y && ((x1 - x0) * (y - y0) - (x - x0) * (y1 - y0)) > 0) { wind++; cross++; }\n"
        "        } else {\n"
        "          if (y1 <= y && ((x1 - x0) * (y - y0) - (x - x0) * (y1 - y0)) < 0) { wind--; cross++; }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return evenOdd ? ((cross & 1) === 1) : (wind !== 0);\n"
        "  };\n"
        "  const _distToSegSq = (px, py, x0, y0, x1, y1) => {\n"
        "    const dx = x1 - x0, dy = y1 - y0, l2 = dx*dx + dy*dy;\n"
        "    if (l2 < EPS) return (px - x0)*(px - x0) + (py - y0)*(py - y0);\n"
        "    const t = Math.max(0, Math.min(1, ((px - x0)*dx + (py - y0)*dy) / l2));\n"
        "    const qx = x0 + t*dx, qy = y0 + t*dy;\n"
        "    return (px - qx)*(px - qx) + (py - qy)*(py - qy);\n"
        "  };\n"
        "  const _pointInStroke = (el, path, px, py) => {\n"
        "    const sw = G._effSvgPropNum(el, 'stroke-width', 1);\n"
        "    if (!(sw > 0)) return false;\n"
        "    const hw = sw * 0.5, hw2 = hw * hw;\n"
        "    const cap = String(G._effSvgProp(el, 'stroke-linecap', 'butt')).toLowerCase();\n"
        "    const join = String(G._effSvgProp(el, 'stroke-linejoin', 'miter')).toLowerCase();\n"
        "    const miterLim = G._effSvgPropNum(el, 'stroke-miterlimit', 4);\n"
        "    for (const sub of path.subpaths) {\n"
        "      const pts = _flattenSubpath(sub);\n"
        "      if (pts.length === 1) {\n"
        "        if (cap === 'round' || cap === 'square') {\n"
        "          if ((px-pts[0][0])*(px-pts[0][0]) + (py-pts[0][1])*(py-pts[0][1]) <= hw2) return true;\n"
        "        }\n"
        "        continue;\n"
        "      }\n"
        "      for (let i = 0; i + 1 < pts.length; i++) {\n"
        "        const x0 = pts[i][0], y0 = pts[i][1], x1 = pts[i+1][0], y1 = pts[i+1][1];\n"
        "        const dx = x1 - x0, dy = y1 - y0, len = Math.hypot(dx, dy);\n"
        "        if (len < EPS) continue;\n"
        "        const nx = dx / len, ny = dy / len;\n"
        "        const proj = (px - x0)*nx + (py - y0)*ny;\n"
        "        const perp = Math.abs(-(px - x0)*ny + (py - y0)*nx);\n"
        "        if (proj >= 0 && proj <= len && perp <= hw) return true;\n"
        "        const isStart = (i === 0 && !sub.closed), isEnd = (i + 2 === pts.length && !sub.closed);\n"
        "        if (isStart) {\n"
        "          if (cap === 'round' && (px-x0)*(px-x0)+(py-y0)*(py-y0) <= hw2) return true;\n"
        "          if (cap === 'square' && proj >= -hw && proj <= 0 && perp <= hw) return true;\n"
        "        }\n"
        "        if (isEnd) {\n"
        "          if (cap === 'round' && (px-x1)*(px-x1)+(py-y1)*(py-y1) <= hw2) return true;\n"
        "          if (cap === 'square' && proj >= len && proj <= len + hw && perp <= hw) return true;\n"
        "        }\n"
        "        if (!isEnd && _distToSegSq(px, py, x1, y1, x1, y1) <= hw2) return true;\n"
        "        if (join === 'miter' && (!isEnd || sub.closed)) {\n"
        "          const jx = x1, jy = y1;\n"
        "          const nxt = (i + 2 < pts.length) ? pts[i+2] : (sub.closed ? pts[1] : null);\n"
        "          if (nxt) {\n"
        "            const dx2 = nxt[0]-jx, dy2 = nxt[1]-jy, l2 = Math.hypot(dx2, dy2);\n"
        "            if (l2 > EPS) {\n"
        "              const u1x = -nx, u1y = -ny, u2x = dx2/l2, u2y = dy2/l2;\n"
        "              const dot = Math.max(-1, Math.min(1, u1x*u2x + u1y*u2y));\n"
        "              const halfSin = Math.sqrt(Math.max(EPS, (1 - dot) * 0.5));\n"
        "              if (1 / halfSin <= miterLim) {\n"
        "                const mLen = hw / halfSin;\n"
        "                const bx = u1x + u2x, by = u1y + u2y, bl = Math.hypot(bx, by);\n"
        "                if (bl > EPS) {\n"
        "                  const dpx = px - jx, dpy = py - jy;\n"
        "                  if (dpx*dpx + dpy*dpy <= mLen*mLen) {\n"
        "                    const p1 = Math.abs(-dpx*ny + dpy*nx), p2 = Math.abs(-dpx*(dy2/l2) + dpy*(dx2/l2));\n"
        "                    if (p1 <= hw && p2 <= hw) return true;\n"
        "                  }\n"
        "                }\n"
        "              }\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  G._parsePathData = _parsePathData; G._normalizePathData = _normalizePathData; G._shapeToPath = _shapeToPath; G._evalSeg = _evalSeg;\n"
        "  G._segLen = _segLen; G._segLenRange = _segLenRange; G._flattenSubpath = _flattenSubpath;\n"
        "  G._pointInFill = _pointInFill; G._pointInStroke = _pointInStroke; G._attrLenPx = _attrLenPx;\n"
        "})();\n";
    std::string path_src;
    path_src.reserve(kSvgPathGeomJs0.size() + kSvgPathGeomJs0_p2.size() + kSvgPathGeomJs1.size());
    path_src.append(kSvgPathGeomJs0);
    path_src.append(kSvgPathGeomJs0_p2);
    path_src.append(kSvgPathGeomJs1);
    eval_boot_script(vm, path_src, "<gravity-svg-path-geom>");

    static constexpr std::string_view kSvgHitTestJs =
        "(function(){\n"
        "  const G = globalThis.__gSvg;\n"
        "  const SVG_NS = G.SVG_NS, EPS = 1e-9;\n"
        "  const INH_PROPS = new Set(['pointer-events','visibility','fill','stroke','stroke-width','stroke-linecap','stroke-linejoin','stroke-miterlimit','fill-rule','font-size','font-family','direction','text-anchor','writing-mode','letter-spacing','word-spacing','text-orientation','dominant-baseline','color']);\n"
        "  const TEXT_CSS_PROPS = new Set(['font-size','font-family','writing-mode','direction','text-anchor','letter-spacing','word-spacing','text-orientation','dominant-baseline','color','stroke-width','stroke-linecap','stroke-linejoin','stroke-miterlimit','fill-rule','stroke','fill','pointer-events','visibility']);\n"
        "  const _effSvgProp = (el, prop, defVal) => {\n"
        "    let cur = el;\n"
        "    const canInh = INH_PROPS.has(prop);\n"
        "    while (cur && cur.nodeType === 1) {\n"
        "      if (cur.style && cur.style.getPropertyValue) {\n"
        "        const sv = String(cur.style.getPropertyValue(prop) || '').trim();\n"
        "        if (sv && sv !== 'inherit') return sv;\n"
        "      }\n"
        "      if (cur.hasAttribute && cur.hasAttribute(prop)) {\n"
        "        const av = String(cur.getAttribute(prop) || '').trim();\n"
        "        if (av && av !== 'inherit') return av;\n"
        "      }\n"
        "      if (!canInh) break;\n"
        "      cur = cur.parentElement;\n"
        "    }\n"
        "    if (TEXT_CSS_PROPS.has(prop) && el && el.nodeType === 1) {\n"
        "      const gcs = G._origGetComputedStyle || globalThis.getComputedStyle;\n"
        "      if (gcs) {\n"
        "        try {\n"
        "          const cs = gcs.call(globalThis, el);\n"
        "          if (cs && cs.getPropertyValue) {\n"
        "            const cv = String(cs.getPropertyValue(prop) || '').trim();\n"
        "            if (cv && cv !== 'inherit') return cv;\n"
        "          }\n"
        "        } catch(_){}\n"
        "      }\n"
        "    }\n"
        "    return defVal;\n"
        "  };\n"
        "  const _effSvgPropNum = (el, prop, defVal) => {\n"
        "    const s = _effSvgProp(el, prop, '');\n"
        "    const p = G._parseLen(s);\n"
        "    return p ? G._lenToPx(p.val, p.unitType, el, 'xy') : defVal;\n"
        "  };\n"
        "  G._effSvgProp = _effSvgProp; G._effSvgPropNum = _effSvgPropNum;\n"
        "  const _getElLocalMatrix = (el) => {\n"
        "    const m = new DOMMatrix();\n"
        "    const t = String(el.localName || '').toLowerCase();\n"
        "    const rawTf = (el.getAttribute && el.getAttribute('transform')) || '';\n"
        "    let cssTf = (el.style && el.style.transform) ? String(el.style.transform).trim() : '';\n"
        "    if (cssTf && cssTf !== 'none') {\n"
        "      try { m.multiplySelf(new DOMMatrix(cssTf)); } catch(_){}\n"
        "    } else if (rawTf) {\n"
        "      for (const item of G._parseSvgTransformList(rawTf)) {\n"
        "        m.multiplySelf(new DOMMatrix([item.a, item.b, item.c, item.d, item.e, item.f]));\n"
        "      }\n"
        "    }\n"
        "    if (G._smilMotionMatrix && el.firstElementChild) {\n"
        "      const sm = G._smilMotionMatrix(el);\n"
        "      if (sm) m.multiplySelf(sm);\n"
        "    }\n"
        "    if (t === 'svg') {\n"
        "      const isNested = !!(el.parentElement && el.parentElement.namespaceURI === SVG_NS);\n"
        "      if (isNested) { const ox = G._attrLenPx(el,'x','x',0), oy = G._attrLenPx(el,'y','y',0); if (ox || oy) m.translateSelf(ox, oy); }\n"
        "      const vb = (el.getAttribute('viewBox') || '').trim().split(/[\\s,]+/).map(Number);\n"
        "      if (vb.length === 4 && vb.every(Number.isFinite) && vb[2] > 0 && vb[3] > 0) {\n"
        "        const br = el.getBoundingClientRect ? el.getBoundingClientRect() : null;\n"
        "        const rw = G._attrLenPx(el,'width','x', br && br.width > 0 ? br.width : 300);\n"
        "        const rh = G._attrLenPx(el,'height','y', br && br.height > 0 ? br.height : 150);\n"
        "        const sx = rw / vb[2], sy = rh / vb[3];\n"
        "        const par = String(el.getAttribute('preserveAspectRatio') || 'xMidYMid meet').trim();\n"
        "        if (par.startsWith('none')) {\n"
        "          m.scaleSelf(sx, sy).translateSelf(-vb[0], -vb[1]);\n"
        "        } else {\n"
        "          const slice = par.indexOf('slice') >= 0;\n"
        "          const sc = slice ? Math.max(sx, sy) : Math.min(sx, sy);\n"
        "          let dx = (rw - vb[2] * sc) * 0.5, dy = (rh - vb[3] * sc) * 0.5;\n"
        "          if (par.indexOf('xMin') >= 0) dx = 0; else if (par.indexOf('xMax') >= 0) dx = rw - vb[2] * sc;\n"
        "          if (par.indexOf('YMin') >= 0) dy = 0; else if (par.indexOf('YMax') >= 0) dy = rh - vb[3] * sc;\n"
        "          m.translateSelf(dx, dy).scaleSelf(sc, sc).translateSelf(-vb[0], -vb[1]);\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return m;\n"
        "  };\n"
        "  const _getCTM = (el, toScreen) => {\n"
        "    const chain = [];\n"
        "    let cur = el, rootSvg = null;\n"
        "    while (cur && cur.nodeType === 1 && cur.namespaceURI === SVG_NS) {\n"
        "      chain.push(cur);\n"
        "      if (String(cur.localName || '').toLowerCase() === 'svg') {\n"
        "        rootSvg = cur;\n"
        "        if (!toScreen && cur !== el) break;\n"
        "      }\n"
        "      cur = cur.parentElement;\n"
        "    }\n"
        "    const res = new DOMMatrix();\n"
        "    if (toScreen && rootSvg) {\n"
        "      const htmlAnc = [];\n"
        "      let hc = rootSvg.parentElement;\n"
        "      while (hc && hc.nodeType === 1) { htmlAnc.push(hc); hc = hc.parentElement; }\n"
        "      let hasAncScaleRot = false;\n"
        "      const ancMat = new DOMMatrix();\n"
        "      for (let k = htmlAnc.length - 1; k >= 0; k--) {\n"
        "        const a = htmlAnc[k];\n"
        "        let tf = (a.style && a.style.transform) ? String(a.style.transform).trim() : '';\n"
        "        if (!tf && globalThis.getComputedStyle) { try { tf = String(globalThis.getComputedStyle(a).transform || '').trim(); } catch(_){} }\n"
        "        if (tf && tf !== 'none') {\n"
        "          try {\n"
        "            const dm = new DOMMatrix(tf);\n"
        "            if (dm.a !== 1 || dm.b !== 0 || dm.c !== 0 || dm.d !== 1) hasAncScaleRot = true;\n"
        "            ancMat.multiplySelf(dm);\n"
        "          } catch(_){}\n"
        "        }\n"
        "      }\n"
        "      if (rootSvg.getBoundingClientRect) {\n"
        "        const br = rootSvg.getBoundingClientRect();\n"
        "        let bx = br.left, by = br.top;\n"
        "        if (globalThis.getComputedStyle) {\n"
        "          try {\n"
        "            const cs = globalThis.getComputedStyle(rootSvg);\n"
        "            const pl = parseFloat(cs.paddingLeft) || 0, pt = parseFloat(cs.paddingTop) || 0;\n"
        "            const bl = parseFloat(cs.borderLeftWidth) || 0, bt = parseFloat(cs.borderTopWidth) || 0;\n"
        "            bx += (pl + bl) * ancMat.a; by += (pt + bt) * ancMat.d;\n"
        "          } catch(_){}\n"
        "        }\n"
        "        res.translateSelf(bx, by);\n"
        "      }\n"
        "      if (hasAncScaleRot) {\n"
        "        res.multiplySelf(new DOMMatrix([ancMat.a, ancMat.b, ancMat.c, ancMat.d, 0, 0]));\n"
        "      }\n"
        "    }\n"
        "    for (let k = chain.length - 1; k >= 0; k--) res.multiplySelf(_getElLocalMatrix(chain[k]));\n"
        "    return res;\n"
        "  };\n"
        "  G._getCTM = _getCTM; G._getElLocalMatrix = _getElLocalMatrix;\n"
        "  const _isOwnSvgDisplayNone = (el) => {\n"
        "    if (!el || el.nodeType !== 1) return false;\n"
        "    if (el.namespaceURI === SVG_NS) {\n"
        "      const sDisp = (el.style && el.style.getPropertyValue) ? String(el.style.getPropertyValue('display') || '').trim().toLowerCase() : '';\n"
        "      if (sDisp === 'none') return true;\n"
        "      if (!sDisp && el.hasAttribute && String(el.getAttribute('display') || '').trim().toLowerCase() === 'none') return true;\n"
        "      return false;\n"
        "    }\n"
        "    if (globalThis.getComputedStyle) {\n"
        "      try { if (String(globalThis.getComputedStyle(el).getPropertyValue('display') || '').trim().toLowerCase() === 'none') return true; } catch(_){}\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _isSvgDisplayNone = (el) => {\n"
        "    let cur = el;\n"
        "    while (cur && cur.nodeType === 1) {\n"
        "      if (_isOwnSvgDisplayNone(cur)) return true;\n"
        "      cur = cur.parentElement;\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _animAttrLenPx = (el, attr, axis, defVal) => {\n"
        "    if (G._smilEvalAttr) {\n"
        "      const sv = G._smilEvalAttr(el, attr);\n"
        "      if (sv !== undefined) { const p = G._parseLen(sv); if (p) return G._lenToPx(p.val, p.unitType, el, axis, p.unitStr); }\n"
        "    }\n"
        "    return G._attrLenPx(el, attr, axis, defVal);\n"
        "  };\n"
        "  const _getBBox = (el, opts, inUse, visited) => {\n"
        "    if (!el) return new DOMRect(0, 0, 0, 0);\n"
        "    const vis = visited || new Set();\n"
        "    if (vis.has(el)) return new DOMRect(0, 0, 0, 0);\n"
        "    const t = String(el.localName || '').toLowerCase();\n"
        "    const wantFill = !(opts && opts.fill === false);\n"
        "    const wantStroke = !!(opts && opts.stroke === true);\n"
        "    const _expandStroke = (bb) => {\n"
        "      if (!wantStroke) return bb;\n"
        "      const sw = G._effSvgPropNum(el, 'stroke-width', 1);\n"
        "      if (!(sw > 0)) return bb;\n"
        "      const hw = sw * 0.5;\n"
        "      return new DOMRect(bb.x - hw, bb.y - hw, bb.width + sw, bb.height + sw);\n"
        "    };\n"
        "    if (t === 'symbol' && !inUse) return new DOMRect(0, 0, 0, 0);\n"
        "    if (_isOwnSvgDisplayNone(el)) return new DOMRect(0, 0, 0, 0);\n"
        "    if (t === 'rect') {\n"
        "      const w = _animAttrLenPx(el,'width','x',0), h = _animAttrLenPx(el,'height','y',0);\n"
        "      if (!(w > 0) || !(h > 0)) return new DOMRect(0, 0, 0, 0);\n"
        "      const bb = new DOMRect(_animAttrLenPx(el,'x','x',0), _animAttrLenPx(el,'y','y',0), w, h);\n"
        "      return wantStroke ? _expandStroke(bb) : (wantFill ? bb : new DOMRect(0,0,0,0));\n"
        "    }\n"
        "    if (t === 'circle') {\n"
        "      const r = _animAttrLenPx(el,'r','xy',0);\n"
        "      if (!(r > 0)) return new DOMRect(0, 0, 0, 0);\n"
        "      const cx=_animAttrLenPx(el,'cx','x',0), cy=_animAttrLenPx(el,'cy','y',0);\n"
        "      const bb = new DOMRect(cx-r, cy-r, r*2, r*2);\n"
        "      return wantStroke ? _expandStroke(bb) : (wantFill ? bb : new DOMRect(0,0,0,0));\n"
        "    }\n"
        "    if (t === 'ellipse') {\n"
        "      const rawRx = G._parseLen(el.getAttribute && el.getAttribute('rx'));\n"
        "      const rawRy = G._parseLen(el.getAttribute && el.getAttribute('ry'));\n"
        "      let rx = (rawRx && rawRx.val >= 0) ? G._lenToPx(rawRx.val, rawRx.unitType, el, 'x', rawRx.unitStr) : -1;\n"
        "      let ry = (rawRy && rawRy.val >= 0) ? G._lenToPx(rawRy.val, rawRy.unitType, el, 'y', rawRy.unitStr) : -1;\n"
        "      if (rx < 0 && ry > 0) rx = ry;\n"
        "      if (ry < 0 && rx > 0) ry = rx;\n"
        "      if (!(rx > 0) || !(ry > 0)) return new DOMRect(0, 0, 0, 0);\n"
        "      const cx=G._attrLenPx(el,'cx','x',0), cy=G._attrLenPx(el,'cy','y',0);\n"
        "      const bb = new DOMRect(cx-rx, cy-ry, rx*2, ry*2);\n"
        "      return wantStroke ? _expandStroke(bb) : (wantFill ? bb : new DOMRect(0,0,0,0));\n"
        "    }\n"
        "    if (t === 'line') {\n"
        "      if (!wantFill && !wantStroke) return new DOMRect(0, 0, 0, 0);\n"
        "      const x1=G._attrLenPx(el,'x1','x',0), y1=G._attrLenPx(el,'y1','y',0), x2=G._attrLenPx(el,'x2','x',0), y2=G._attrLenPx(el,'y2','y',0);\n"
        "      const bb = new DOMRect(Math.min(x1,x2), Math.min(y1,y2), Math.abs(x2-x1), Math.abs(y2-y1));\n"
        "      if (wantStroke) {\n"
        "        const sw = G._effSvgPropNum(el, 'stroke-width', 1);\n"
        "        if (sw > 0) {\n"
        "          const hw = sw * 0.5;\n"
        "          const cap = String(G._effSvgProp(el, 'stroke-linecap', 'butt')).toLowerCase();\n"
        "          const padCap = (cap === 'round' || cap === 'square') ? hw : 0;\n"
        "          const horiz = (Math.abs(y2 - y1) < EPS && Math.abs(x2 - x1) > EPS);\n"
        "          const vert = (Math.abs(x2 - x1) < EPS && Math.abs(y2 - y1) > EPS);\n"
        "          if (horiz) return new DOMRect(bb.x - padCap, bb.y - hw, bb.width + 2*padCap, sw);\n"
        "          if (vert) return new DOMRect(bb.x - hw, bb.y - padCap, sw, bb.height + 2*padCap);\n"
        "          if (Math.abs(x2 - x1) < EPS && Math.abs(y2 - y1) < EPS) return padCap > 0 ? new DOMRect(bb.x - hw, bb.y - hw, sw, sw) : bb;\n"
        "          return _expandStroke(bb);\n"
        "        }\n"
        "      }\n"
        "      return bb;\n"
        "    }\n"
        "    if (t === 'path' || t === 'polyline' || t === 'polygon') {\n"
        "      if (!wantFill && !wantStroke) return new DOMRect(0, 0, 0, 0);\n"
        "      const p = G._shapeToPath(el);\n"
        "      let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;\n"
        "      const hasSegs = p.segs && p.segs.length > 0;\n"
        "      if (hasSegs) {\n"
        "        for (const sub of p.subpaths) {\n"
        "          for (const pt of G._flattenSubpath(sub)) {\n"
        "            if (pt[0] < x0) x0 = pt[0]; if (pt[0] > x1) x1 = pt[0];\n"
        "            if (pt[1] < y0) y0 = pt[1]; if (pt[1] > y1) y1 = pt[1];\n"
        "          }\n"
        "        }\n"
        "      } else if (p.subpaths && p.subpaths.length > 0) {\n"
        "        const lastSub = p.subpaths[p.subpaths.length - 1];\n"
        "        x0 = x1 = lastSub.sx; y0 = y1 = lastSub.sy;\n"
        "      }\n"
        "      if (!Number.isFinite(x0)) return new DOMRect(0, 0, 0, 0);\n"
        "      const bb = new DOMRect(x0, y0, x1 - x0, y1 - y0);\n";
    static constexpr std::string_view kSvgHitTestJs_p2 =
        "      if (wantStroke && hasSegs) {\n"
        "        const sw = G._effSvgPropNum(el, 'stroke-width', 1);\n"
        "        if (sw > 0) {\n"
        "          const hw = sw * 0.5;\n"
        "          const cap = String(G._effSvgProp(el, 'stroke-linecap', 'butt')).toLowerCase();\n"
        "          const padCap = (cap === 'round' || cap === 'square') ? hw : 0;\n"
        "          if (bb.width === 0 && bb.height === 0) return padCap > 0 ? new DOMRect(x0 - hw, y0 - hw, sw, sw) : bb;\n"
        "          if (bb.height === 0) return new DOMRect(x0 - padCap, y0 - hw, bb.width + 2*padCap, sw);\n"
        "          if (bb.width === 0) return new DOMRect(x0 - hw, y0 - padCap, sw, bb.height + 2*padCap);\n"
        "          return _expandStroke(bb);\n"
        "        }\n"
        "      }\n"
        "      return bb;\n"
        "    }\n"
        "    if ((t === 'text' || t === 'tspan' || t === 'textpath') && G._layoutSvgText) {\n"
        "      return G._layoutSvgText(el).bbox;\n"
        "    }\n"
        "    if (t === 'image' || t === 'foreignobject') {\n"
        "      const rawW = G._parseLen(el.getAttribute && el.getAttribute('width'));\n"
        "      const rawH = G._parseLen(el.getAttribute && el.getAttribute('height'));\n"
        "      let w = (rawW && rawW.val >= 0) ? G._lenToPx(rawW.val, rawW.unitType, el, 'x', rawW.unitStr) : -1;\n"
        "      let h = (rawH && rawH.val >= 0) ? G._lenToPx(rawH.val, rawH.unitType, el, 'y', rawH.unitStr) : -1;\n"
        "      if (t === 'image' && (w < 0 || h < 0) && G._readSvgHref(el)) {\n"
        "        let iw = 0, ih = 0;\n"
        "        const br = el.getBoundingClientRect ? el.getBoundingClientRect() : null;\n"
        "        if (br && br.width > 0 && br.height > 0) { iw = br.width; ih = br.height; }\n"
        "        if ((iw <= 0 || ih <= 0) && typeof globalThis._gravityProbeImage === 'function') {\n"
        "          try {\n"
        "            const rawHref = G._readSvgHref(el);\n"
        "            const baseU = (el.ownerDocument && el.ownerDocument.baseURI) || (globalThis.location && globalThis.location.href) || '';\n"
        "            const resolvedU = baseU ? new URL(rawHref, baseU).href : (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(rawHref) ? rawHref : '');\n"
        "            const pr = resolvedU ? globalThis._gravityProbeImage(resolvedU) : null;\n"
        "            if (pr && pr.ok && pr.w > 0 && pr.h > 0) { iw = pr.w; ih = pr.h; }\n"
        "          } catch(_){}\n"
        "        }\n"
        "        if (iw > 0 && ih > 0) {\n"
        "          if (w < 0 && h > 0) w = h * (iw / ih);\n"
        "          else if (h < 0 && w > 0) h = w * (ih / iw);\n"
        "          else if (w < 0 && h < 0) { w = iw; h = ih; }\n"
        "        }\n"
        "      }\n"
        "      if (!(w > 0) || !(h > 0)) return new DOMRect(0, 0, 0, 0);\n"
        "      return new DOMRect(G._attrLenPx(el,'x','x',0), G._attrLenPx(el,'y','y',0), w, h);\n"
        "    }\n"
        "    if (t === 'use') {\n"
        "      const href = G._readSvgHref ? G._readSvgHref(el) : '';\n"
        "      if (!href || !href.startsWith('#')) return new DOMRect(0, 0, 0, 0);\n"
        "      const doc = el.ownerDocument || globalThis.document;\n"
        "      const ref = doc && doc.getElementById ? doc.getElementById(href.slice(1)) : null;\n"
        "      if (!ref || ref === el || vis.has(ref)) return new DOMRect(0, 0, 0, 0);\n"
        "      const nv = new Set(vis); nv.add(el);\n"
        "      const rb = _getBBox(ref, opts, true, nv);\n"
        "      if (rb.width === 0 && rb.height === 0 && rb.x === 0 && rb.y === 0) return rb;\n"
        "      const ux = G._attrLenPx(el,'x','x',0), uy = G._attrLenPx(el,'y','y',0);\n"
        "      return new DOMRect(rb.x + ux, rb.y + uy, rb.width, rb.height);\n"
        "    }\n"
        "    if (G._effSvgProp(el, 'display', 'inline').toLowerCase() === 'none') return new DOMRect(0, 0, 0, 0);\n"
        "    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;\n"
        "    if (el.children) {\n"
        "      const nv = new Set(vis); nv.add(el);\n"
        "      for (let k = 0; k < el.children.length; k++) {\n"
        "        const ch = el.children[k];\n"
        "        const ct = String(ch.localName || '').toLowerCase();\n"
        "        if (ct === 'defs' || ct === 'title' || ct === 'desc' || ct === 'metadata' || ct === 'style' || ct === 'script') continue;\n"
        "        const cb = _getBBox(ch, opts, false, nv);\n"
        "        if (cb.width === 0 && cb.height === 0 && cb.x === 0 && cb.y === 0) continue;\n"
        "        const lm = _getElLocalMatrix(ch);\n"
        "        for (const [cx, cy] of [[cb.x,cb.y],[cb.x+cb.width,cb.y],[cb.x,cb.y+cb.height],[cb.x+cb.width,cb.y+cb.height]]) {\n"
        "          const tp = lm.transformPoint({ x: cx, y: cy });\n"
        "          if (tp.x < x0) x0 = tp.x; if (tp.x > x1) x1 = tp.x;\n"
        "          if (tp.y < y0) y0 = tp.y; if (tp.y > y1) y1 = tp.y;\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return Number.isFinite(x0) ? new DOMRect(x0, y0, x1 - x0, y1 - y0) : new DOMRect(0,0,0,0);\n"
        "  };\n"
        "  G._getBBox = _getBBox;\n"
        "  /* SVG 2 §15.4 pointer-events hit-test evaluation */\n"
        "  const SKIP_TAGS = new Set(['defs','clippath','mask','pattern','marker','symbol','lineargradient','radialgradient','filter','title','desc','metadata','style','script']);\n"
        "  const GEOM_TAGS = new Set(['rect','circle','ellipse','line','polyline','polygon','path']);\n"
        "  const _svgPointerMatch = (pe, vis, fill, stroke, inFill, inStroke) => {\n"
        "    const mode = String(pe || 'auto').toLowerCase();\n"
        "    if (mode === 'none') return false;\n"
        "    const isVis = String(vis || 'visible').toLowerCase() === 'visible';\n"
        "    const hasFill = String(fill || 'black').toLowerCase() !== 'none';\n"
        "    const hasStroke = String(stroke || 'none').toLowerCase() !== 'none';\n"
        "    if (mode === 'auto' || mode === 'visiblepainted') return isVis && ((inFill && hasFill) || (inStroke && hasStroke));\n"
        "    if (mode === 'visiblefill') return isVis && inFill;\n"
        "    if (mode === 'visiblestroke') return isVis && inStroke;\n"
        "    if (mode === 'visible') return isVis && (inFill || inStroke);\n"
        "    if (mode === 'painted') return (inFill && hasFill) || (inStroke && hasStroke);\n"
        "    if (mode === 'fill') return inFill;\n"
        "    if (mode === 'stroke') return inStroke;\n"
        "    if (mode === 'all') return inFill || inStroke;\n"
        "    return isVis && ((inFill && hasFill) || (inStroke && hasStroke));\n"
        "  };\n"
        "  const _svgHitTestSubtree = (svgEl, clientX, clientY) => {\n"
        "    const stack = [];\n"
        "    const collect = (node) => {\n"
        "      if (!node || node.nodeType !== 1) return;\n"
        "      const t = String(node.localName || '').toLowerCase();\n"
        "      if (SKIP_TAGS.has(t)) return;\n"
        "      if (_effSvgProp(node, 'display', 'inline').toLowerCase() === 'none') return;\n"
        "      if (GEOM_TAGS.has(t) || t === 'text' || t === 'image') stack.push(node);\n"
        "      if (t !== 'text' && node.children) { for (let k = 0; k < node.children.length; k++) collect(node.children[k]); }\n"
        "    };\n"
        "    collect(svgEl);\n"
        "    for (let k = stack.length - 1; k >= 0; k--) {\n"
        "      const el = stack[k];\n"
        "      const t = String(el.localName || '').toLowerCase();\n"
        "      const ctm = _getCTM(el, true);\n"
        "      const inv = ctm.inverse();\n"
        "      if (!Number.isFinite(inv.a)) continue;\n"
        "      const lp = inv.transformPoint({ x: clientX, y: clientY });\n"
        "      let inFill = false, inStroke = false;\n"
        "      if (GEOM_TAGS.has(t)) {\n"
        "        const path = G._shapeToPath(el);\n"
        "        const evenOdd = _effSvgProp(el, 'fill-rule', 'nonzero').toLowerCase() === 'evenodd';\n"
        "        inFill = G._pointInFill(path, lp.x, lp.y, evenOdd);\n"
        "        inStroke = G._pointInStroke(el, path, lp.x, lp.y);\n"
        "      } else if (t === 'text') {\n"
        "        const lay = G._layoutSvgText ? G._layoutSvgText(el) : null;\n"
        "        if (lay && lay.cells) {\n"
        "          for (let ci = lay.cells.length - 1; ci >= 0; ci--) {\n"
        "            const cell = lay.cells[ci];\n"
        "            if (lp.x >= cell.x && lp.x <= cell.x + cell.w && lp.y >= cell.y && lp.y <= cell.y + cell.h) {\n"
        "              const tgt = cell.owner || el;\n"
        "              const peT = _effSvgProp(tgt, 'pointer-events', 'auto');\n"
        "              const visT = _effSvgProp(tgt, 'visibility', 'visible');\n"
        "              const fillT = _effSvgProp(tgt, 'fill', 'black');\n"
        "              const strokeT = _effSvgProp(tgt, 'stroke', 'none');\n"
        "              if (_svgPointerMatch(peT, visT, fillT, strokeT, true, true)) return tgt;\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "        continue;\n"
        "      } else if (t === 'image') {\n"
        "        const bb = _getBBox(el);\n"
        "        inFill = (lp.x >= bb.x && lp.x <= bb.x + bb.width && lp.y >= bb.y && lp.y <= bb.y + bb.height);\n"
        "      }\n"
        "      if (!inFill && !inStroke) continue;\n"
        "      const pe = _effSvgProp(el, 'pointer-events', 'auto');\n"
        "      const vis = _effSvgProp(el, 'visibility', 'visible');\n"
        "      const fill = _effSvgProp(el, 'fill', 'black');\n"
        "      const stroke = _effSvgProp(el, 'stroke', 'none');\n"
        "      if (_svgPointerMatch(pe, vis, fill, stroke, inFill, inStroke)) return el;\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _pointInBorderRadius = (el, br, cx, cy) => {\n"
        "    if (!el || !br || !globalThis.getComputedStyle) return true;\n"
        "    const cs = globalThis.getComputedStyle(el);\n"
        "    const w = br.width, h = br.height;\n"
        "    if (!(w > 0 && h > 0)) return true;\n"
        "    const parseR = (prop) => {\n"
        "      const raw = String(cs.getPropertyValue(prop) || '').trim();\n"
        "      if (!raw || raw === '0px' || raw === '0') return [0, 0];\n"
        "      const ps = raw.split(/\\s+/);\n"
        "      const cv = (tok, dim) => { const m = tok.match(/^([+-]?(?:\\d+\\.?\\d*|\\.\\d+))(%|px)?$/i); if (!m) return 0; const n = parseFloat(m[1]); return m[2] === '%' ? (dim * n * 0.01) : n; };\n"
        "      const rx = Math.max(0, cv(ps[0], w)), ry = Math.max(0, cv(ps[1] || ps[0], h));\n"
        "      return [rx, ry];\n"
        "    };\n"
        "    const tl = parseR('border-top-left-radius'), tr = parseR('border-top-right-radius');\n"
        "    const brC = parseR('border-bottom-right-radius'), bl = parseR('border-bottom-left-radius');\n"
        "    const sumH1 = tl[0] + tr[0], sumH2 = bl[0] + brC[0], sumV1 = tl[1] + bl[1], sumV2 = tr[1] + brC[1];\n"
        "    const f = Math.min(1, sumH1 > 0 ? w / sumH1 : 1, sumH2 > 0 ? w / sumH2 : 1, sumV1 > 0 ? h / sumV1 : 1, sumV2 > 0 ? h / sumV2 : 1);\n"
        "    const lx = cx - br.left, ty = cy - br.top;\n"
        "    const chk = (rx, ry, ox, oy) => { const dx = (lx - ox) / rx, dy = (ty - oy) / ry; return dx * dx + dy * dy <= 1 + 1e-6; };\n"
        "    if (tl[0] * f > 0 && tl[1] * f > 0 && lx < tl[0] * f && ty < tl[1] * f && !chk(tl[0] * f, tl[1] * f, tl[0] * f, tl[1] * f)) return false;\n"
        "    if (tr[0] * f > 0 && tr[1] * f > 0 && lx > w - tr[0] * f && ty < tr[1] * f && !chk(tr[0] * f, tr[1] * f, w - tr[0] * f, tr[1] * f)) return false;\n"
        "    if (brC[0] * f > 0 && brC[1] * f > 0 && lx > w - brC[0] * f && ty > h - brC[1] * f && !chk(brC[0] * f, brC[1] * f, w - brC[0] * f, h - brC[1] * f)) return false;\n"
        "    if (bl[0] * f > 0 && bl[1] * f > 0 && lx < bl[0] * f && ty > h - bl[1] * f && !chk(bl[0] * f, bl[1] * f, bl[0] * f, h - bl[1] * f)) return false;\n"
        "    return true;\n"
        "  };\n"
        "  const _wrapEfp = (orig) => function(x, y) {\n"
        "    const cx = Number(x), cy = Number(y);\n"
        "    if (!Number.isFinite(cx) || !Number.isFinite(cy)) return null;\n"
        "    const svgs = this.querySelectorAll ? this.querySelectorAll('svg') : [];\n"
        "    for (let i = svgs.length - 1; i >= 0; i--) {\n"
        "      const sv = svgs[i];\n"
        "      if (sv.namespaceURI !== SVG_NS) continue;\n"
        "      if (sv.parentElement && sv.parentElement.namespaceURI === SVG_NS) continue;\n"
        "      const br = sv.getBoundingClientRect ? sv.getBoundingClientRect() : null;\n"
        "      if (br && cx >= br.left && cx <= br.right && cy >= br.top && cy <= br.bottom && _pointInBorderRadius(sv, br, cx, cy)) {\n"
        "        const hit = _svgHitTestSubtree(sv, cx, cy);\n"
        "        if (hit) return G._upgradeSvgNode ? G._upgradeSvgNode(hit) : hit;\n"
        "        const pe = _effSvgProp(sv, 'pointer-events', 'auto').toLowerCase();\n"
        "        if (pe !== 'none') return G._upgradeSvgNode ? G._upgradeSvgNode(sv) : sv;\n"
        "      }\n"
        "    }\n"
        "    const r = orig ? orig.call(this, cx, cy) : null;\n"
        "    return (r && G._upgradeSvgNode) ? G._upgradeSvgNode(r) : r;\n"
        "  };\n"
        "  if (globalThis.Document && globalThis.Document.prototype && globalThis.Document.prototype.elementFromPoint) {\n"
        "    const wrapped = _wrapEfp(globalThis.Document.prototype.elementFromPoint);\n"
        "    globalThis.Document.prototype.elementFromPoint = wrapped;\n"
        "    if (globalThis.document) globalThis.document.elementFromPoint = wrapped;\n"
        "  }\n"
        "  if (globalThis.ShadowRoot && globalThis.ShadowRoot.prototype && globalThis.ShadowRoot.prototype.elementFromPoint) {\n"
        "    globalThis.ShadowRoot.prototype.elementFromPoint = _wrapEfp(globalThis.ShadowRoot.prototype.elementFromPoint);\n"
        "  }\n"
        "})();\n";
    {
        std::string kSvgHitTestJs_buf;
        kSvgHitTestJs_buf.reserve(kSvgHitTestJs.size() + kSvgHitTestJs_p2.size());
        kSvgHitTestJs_buf.append(kSvgHitTestJs);
        kSvgHitTestJs_buf.append(kSvgHitTestJs_p2);
        eval_boot_script(vm, kSvgHitTestJs_buf, "<gravity-svg-hittest>");
    }
}

/* SVG 2 Text Metrics (SVGTextContentElement), SVGAElement Linking, and Complete SVG 2 Class Hierarchy */
static void install_svg_elements_and_text_post_boot(QuickJsVmState* vm) {
    static constexpr std::string_view kSvgTextAndLinkJs0 =
        "(function(){\n"
        "  const G = globalThis.__gSvg;\n"
        "  const SVG_NS = G.SVG_NS, XLINK_NS = G.XLINK_NS;\n"
        "  const DEF_FS = 16, ASCENT_RATIO = 0.8, ADVANCE_RATIO = 0.6, RAD2DEG = 180 / Math.PI;\n"
        "  const _isRtlChar = ch => /[\\u0590-\\u05FF\\u0600-\\u06FF\\u0750-\\u077F\\u08A0-\\u08FF\\uFB50-\\uFDFF\\uFE70-\\uFEFF]/.test(ch);\n"
        "  const _isLtrChar = ch => /[A-Za-z0-9\\u00C0-\\u024F\\u0370-\\u052F]/.test(ch);\n"
        "  const _isCombMark = ch => /[\\u0300-\\u036F\\u1AB0-\\u1AFF\\u1DC0-\\u1DFF\\u20D0-\\u20FF\\uFE20-\\uFE2F]/.test(ch);\n"
        "  const _parseLenList = (el, attr, axis) => {\n"
        "    const raw = (el.getAttribute && el.getAttribute(attr) || '').trim();\n"
        "    if (!raw) return [];\n"
        "    const out = [];\n"
        "    for (const tok of raw.split(/[\\s,]+/)) { const p = G._parseLen(tok); if (!p) break; out.push(G._lenToPx(p.val, p.unitType, el, axis, p.unitStr)); }\n"
        "    return out;\n"
        "  };\n"
        "  const _parseNumList = (el, attr) => {\n"
        "    const raw = (el.getAttribute && el.getAttribute(attr) || '').trim();\n"
        "    return raw ? (raw.match(/[+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:e[+-]?\\d+)?/gi) || []).map(Number).filter(Number.isFinite) : [];\n"
        "  };\n"
        "  const _isXmlSpacePreserve = (el) => {\n"
        "    let cur = el;\n"
        "    while (cur && cur.nodeType === 1) {\n"
        "      const xs = (cur.getAttribute && (cur.getAttribute('xml:space') || (cur.getAttributeNS && cur.getAttributeNS('http://www.w3.org/XML/1998/namespace', 'space')))) || '';\n"
        "      if (xs === 'preserve') return true;\n"
        "      if (xs === 'default') return false;\n"
        "      cur = cur.parentElement;\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _segDeriv = (seg, t) => {\n"
        "    if (seg.k === 'L') return [seg.x1 - seg.x0, seg.y1 - seg.y0];\n"
        "    if (seg.k === 'Q') return [2*(1-t)*(seg.cx - seg.x0) + 2*t*(seg.x1 - seg.cx), 2*(1-t)*(seg.cy - seg.y0) + 2*t*(seg.y1 - seg.cy)];\n"
        "    if (seg.k === 'C') { const mt = 1 - t; return [3*mt*mt*(seg.c1x - seg.x0) + 6*mt*t*(seg.c2x - seg.c1x) + 3*t*t*(seg.x1 - seg.c2x), 3*mt*mt*(seg.c1y - seg.y0) + 6*mt*t*(seg.c2y - seg.c1y) + 3*t*t*(seg.y1 - seg.c2y)]; }\n"
        "    const a = seg.a, th = a.theta1 + a.dtheta * t, ct = Math.cos(th), st = Math.sin(th);\n"
        "    return [(-a.cp * a.rx * st - a.sp * a.ry * ct) * a.dtheta, (-a.sp * a.rx * st + a.cp * a.ry * ct) * a.dtheta];\n"
        "  };\n"
        "  const _evalPathAtDist = (p, dist, mat) => {\n"
        "    if (!p || (!p.segs.length && (!p.subpaths || !p.subpaths.length))) return null;\n"
        "    let pt = [0, 0], dir = [1, 0];\n"
        "    if (!p.segs.length) {\n"
        "      pt = [p.subpaths[0].sx, p.subpaths[0].sy];\n"
        "    } else {\n"
        "      let tot = 0; for (const s of p.segs) tot += G._segLen(s);\n"
        "      const target = Math.max(0, Math.min(tot, dist));\n"
        "      let acc = 0, found = false;\n"
        "      for (const seg of p.segs) {\n"
        "        const sl = G._segLen(seg);\n"
        "        if (acc + sl >= target || seg === p.segs[p.segs.length - 1]) {\n"
        "          const rem = Math.max(0, Math.min(sl, target - acc));\n"
        "          let t = 0;\n"
        "          if (seg.k === 'L') t = sl > 0 ? rem / sl : 0;\n"
        "          else { let lo = 0, hi = 1; for (let it = 0; it < 20; it++) { const mid = (lo + hi) * 0.5; if (G._segLenRange(seg, 0, mid) < rem) lo = mid; else hi = mid; } t = (lo + hi) * 0.5; }\n"
        "          pt = G._evalSeg(seg, t); dir = _segDeriv(seg, t); found = true; break;\n"
        "        }\n"
        "        acc += sl;\n"
        "      }\n"
        "      if (!found) pt = [p.subpaths[0].sx, p.subpaths[0].sy];\n"
        "    }\n"
        "    if (mat) {\n"
        "      const tp = mat.transformPoint({ x: pt[0], y: pt[1] });\n"
        "      const dx = mat.a * dir[0] + mat.c * dir[1], dy = mat.b * dir[0] + mat.d * dir[1];\n"
        "      pt = [tp.x, tp.y]; dir = [dx, dy];\n"
        "    }\n"
        "    const dLen = Math.hypot(dir[0], dir[1]);\n"
        "    const ang = dLen > 1e-9 ? Math.atan2(dir[1], dir[0]) : 0;\n"
        "    return { x: pt[0], y: pt[1], ux: dLen > 1e-9 ? dir[0] / dLen : 1, uy: dLen > 1e-9 ? dir[1] / dLen : 0, deg: ang * RAD2DEG };\n"
        "  };\n"
        "  G._evalPathAtDist = _evalPathAtDist;\n"
        "  const _resolveTextPathGeom = (tpEl) => {\n"
        "    const inlineP = (tpEl.getAttribute && tpEl.getAttribute('path')) || '';\n"
        "    if (inlineP.trim()) {\n"
        "      const parsed = G._parsePathData(inlineP);\n"
        "      if (parsed && parsed.subpaths && parsed.subpaths.length > 0) return { path: parsed, mat: null, pathLength: 0 };\n"
        "    }\n"
        "    const href = G._readSvgHref ? G._readSvgHref(tpEl) : '';\n"
        "    if (!href || !href.startsWith('#')) return null;\n"
        "    const doc = tpEl.ownerDocument || globalThis.document;\n"
        "    const ref = doc && doc.getElementById ? doc.getElementById(href.slice(1)) : null;\n"
        "    if (!ref) return null;\n"
        "    const parsed = G._shapeToPath(ref);\n"
        "    if (!parsed || (!parsed.segs.length && (!parsed.subpaths || !parsed.subpaths.length))) return null;\n"
        "    const plRaw = parseFloat(ref.getAttribute && ref.getAttribute('pathLength'));\n"
        "    const mat = G._getElLocalMatrix ? G._getElLocalMatrix(ref) : null;\n"
        "    return { path: parsed, mat, pathLength: (Number.isFinite(plRaw) && plRaw > 0) ? plRaw : 0 };\n"
        "  };\n";
    static constexpr std::string_view kSvgTextAndLinkJs1 =
        "  const _layoutSvgText = (el) => {\n"
        "    const rootText = (String(el.localName||'').toLowerCase() === 'text') ? el : ((el.closest && el.closest('text')) || el);\n"
        "    const chars = [];\n"
        "    const _isDescOrSelf = (node, anc) => { let cur = node; while (cur) { if (cur === anc) return true; cur = cur.parentElement; } return false; };\n"
        "    const elemRanges = [];\n"
        "    const walk = (node, curEl, curTp) => {\n"
        "      if (!node) return;\n"
        "      if (node.nodeType === 3 || node.nodeType === 4) {\n"
        "        const raw = String(node.data || '');\n"
        "        const pres = _isXmlSpacePreserve(curEl);\n"
        "        let prevSpace = chars.length > 0 ? (chars[chars.length - 1].ch === ' ') : true;\n"
        "        for (let i = 0; i < raw.length; i++) {\n"
        "          let ch = raw[i];\n"
        "          if (pres) {\n"
        "            if (ch === '\\r' || ch === '\\n' || ch === '\\t') ch = ' ';\n"
        "            chars.push({ ch, el: curEl, node, offset: i, idx: chars.length, tp: curTp });\n"
        "          } else {\n"
        "            if (ch === '\\r' || ch === '\\n' || ch === '\\t' || ch === ' ') {\n"
        "              if (!prevSpace) { chars.push({ ch: ' ', el: curEl, node, offset: i, idx: chars.length, tp: curTp }); prevSpace = true; }\n"
        "            } else {\n"
        "              chars.push({ ch, el: curEl, node, offset: i, idx: chars.length, tp: curTp }); prevSpace = false;\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "        return;\n"
        "      }\n"
        "      if (node.nodeType === 1) {\n"
        "        if (G._effSvgProp(node, 'display', 'inline').toLowerCase() === 'none') return;\n"
        "        const lt = String(node.localName || '').toLowerCase();\n"
        "        const nextTp = (lt === 'textpath') ? node : curTp;\n"
        "        const st = chars.length;\n"
        "        for (let c = node.firstChild; c; c = c.nextSibling) walk(c, node, nextTp);\n"
        "        const en = chars.length;\n"
        "        elemRanges.push({ el: node, start: st, end: en });\n"
        "      }\n"
        "    };\n"
        "    walk(rootText, rootText, null);\n"
        "    if (!_isXmlSpacePreserve(rootText)) {\n"
        "      while (chars.length > 0 && chars[chars.length - 1].ch === ' ') chars.pop();\n"
        "    }\n"
        "    const n = chars.length;\n"
        "    if (n === 0) return { cells: [], chars: [], bbox: new DOMRect(0, 0, 0, 0), totalLen: 0 };\n"
        "    const ax = new Array(n).fill(null), ay = new Array(n).fill(null);\n"
        "    const adx = new Array(n).fill(0), ady = new Array(n).fill(0), arot = new Array(n).fill(null);\n"
        "    /* Apply outer-to-inner x/y/dx/dy/rotate lists so inner <tspan> overrides outer <text> */\n"
        "    for (let ri = elemRanges.length - 1; ri >= 0; ri--) {\n"
        "      const rg = elemRanges[ri];\n"
        "      const ex = _parseLenList(rg.el, 'x', 'x'), ey = _parseLenList(rg.el, 'y', 'y');\n"
        "      const edx = _parseLenList(rg.el, 'dx', 'x'), edy = _parseLenList(rg.el, 'dy', 'y');\n"
        "      const erot = _parseNumList(rg.el, 'rotate');\n"
        "      for (let k = 0; k < ex.length && rg.start + k < rg.end; k++) ax[rg.start + k] = ex[k];\n"
        "      for (let k = 0; k < ey.length && rg.start + k < rg.end; k++) ay[rg.start + k] = ey[k];\n"
        "      for (let k = 0; k < edx.length && rg.start + k < rg.end; k++) adx[rg.start + k] += edx[k];\n"
        "      for (let k = 0; k < edy.length && rg.start + k < rg.end; k++) ady[rg.start + k] += edy[k];\n"
        "      if (erot.length) { for (let k = rg.start; k < rg.end; k++) arot[k] = erot[Math.min(k - rg.start, erot.length - 1)]; }\n"
        "    }\n"
        "    const _svgEffZoom = (node) => {\n"
        "      let z = 1, cur = node;\n"
        "      const zRules = [];\n"
        "      const doc = node && node.ownerDocument;\n"
        "      const txts = (doc === globalThis.document && globalThis._gravityFastStyleTexts) ? globalThis._gravityFastStyleTexts() : (doc && doc.querySelectorAll ? Array.from(doc.querySelectorAll('style')).map(s => s.textContent || '') : []);\n"
        "      for (const tx of txts) {\n"
        "        if (tx.indexOf('zoom') < 0) continue;\n"
        "        const rx = /([^{}]+)\\{([^}]*zoom\\s*:\\s*([0-9.]+%?)[^{}]*)\\}/gi; let m;\n"
        "        while ((m = rx.exec(tx)) !== null) {\n"
        "          const v = m[3].endsWith('%') ? (parseFloat(m[3]) * 0.01) : parseFloat(m[3]);\n"
        "          if (Number.isFinite(v) && v > 0) zRules.push([m[1].trim(), v]);\n"
        "        }\n"
        "      }\n"
        "      while (cur && cur.nodeType === 1) {\n"
        "        let ez = 1;\n"
        "        for (const [sel, v] of zRules) { try { if (cur.matches && cur.matches(sel)) ez = v; } catch(_) {} }\n"
        "        const inlZ = (cur.style && cur.style.getPropertyValue) ? String(cur.style.getPropertyValue('zoom') || '').trim() : '';\n"
        "        if (inlZ) { const v = inlZ.endsWith('%') ? (parseFloat(inlZ) * 0.01) : parseFloat(inlZ); if (Number.isFinite(v) && v > 0) ez = v; }\n"
        "        else if (ez === 1 && globalThis.getComputedStyle) {\n"
        "          const cs = globalThis.getComputedStyle(cur);\n"
        "          const zv = cs ? parseFloat(cs.getPropertyValue('zoom')) : NaN;\n"
        "          if (Number.isFinite(zv) && zv > 0 && Math.abs(zv - 1) > 1e-6) ez = zv;\n"
        "        }\n"
        "        z *= ez;\n"
        "        cur = cur.parentElement;\n"
        "      }\n"
        "      return z;\n"
        "    };\n"
        "    const _txtZoom = _svgEffZoom(rootText);\n"
        "    const fs = (G._effSvgPropNum(rootText, 'font-size', DEF_FS) || DEF_FS) / _txtZoom;\n"
        "    const ff = String(G._effSvgProp(rootText, 'font-family', '')).toLowerCase();\n"
        "    const isAhem = ff.indexOf('ahem') >= 0;\n"
        "    const wm = String(G._effSvgProp(rootText, 'writing-mode', 'horizontal-tb')).toLowerCase();\n"
        "    const isSidewaysLr = (wm === 'sideways-lr');\n"
        "    const isSidewaysRl = (wm === 'sideways-rl');\n"
        "    const vert = (wm === 'vertical-rl' || wm === 'vertical-lr' || wm === 'tb' || wm === 'tb-rl' || isSidewaysRl || isSidewaysLr);\n"
        "    const textOrient = String(G._effSvgProp(rootText, 'text-orientation', 'mixed')).toLowerCase();\n"
        "    const dir = String(G._effSvgProp(rootText, 'direction', 'ltr')).toLowerCase();\n"
        "    const baseRtl = (dir === 'rtl');\n"
        "    const anchor = String(G._effSvgProp(rootText, 'text-anchor', 'start')).toLowerCase();\n"
        "    const lsPx = G._effSvgPropNum(rootText, 'letter-spacing', 0) || 0;\n"
        "    const wsPx = G._effSvgPropNum(rootText, 'word-spacing', 0) || 0;\n"
        "    const charAdv = (ch, chFs, chEl) => {\n"
        "      if (_isCombMark(ch)) return 0;\n"
        "      const cls = G._effSvgPropNum(chEl, 'letter-spacing', lsPx) || 0;\n"
        "      const cws = (ch === ' ') ? (G._effSvgPropNum(chEl, 'word-spacing', wsPx) || 0) : 0;\n"
        "      const cff = String(G._effSvgProp(chEl, 'font-family', ff)).toLowerCase();\n"
        "      const base = (cff.indexOf('ahem') >= 0) ? chFs : (ch === ' ' ? chFs * 0.25 : chFs * ADVANCE_RATIO);\n"
        "      return base + cls + cws;\n"
        "    };\n"
        "    const dirs = chars.map(c => _isRtlChar(c.ch) ? 1 : (_isLtrChar(c.ch) ? 0 : -1));\n"
        "    for (let i = 0; i < n; i++) {\n"
        "      if (dirs[i] === -1) {\n"
        "        let pv = baseRtl ? 1 : 0, nx = baseRtl ? 1 : 0;\n"
        "        for (let l = i - 1; l >= 0; l--) if (dirs[l] !== -1) { pv = dirs[l]; break; }\n"
        "        for (let r = i + 1; r < n; r++) if (dirs[r] !== -1) { nx = dirs[r]; break; }\n"
        "        dirs[i] = (pv === nx) ? pv : (baseRtl ? 1 : 0);\n"
        "      }\n"
        "    }\n"
        "    const runs = [];\n"
        "    for (let i = 0; i < n; ) { const d = dirs[i]; let j = i + 1; while (j < n && dirs[j] === d) j++; runs.push({ start: i, end: j, rtl: d === 1 }); i = j; }\n"
        "    const visRuns = baseRtl ? runs.slice().reverse() : runs;\n"
        "    const visOrder = [];\n"
        "    for (const run of visRuns) { if (run.rtl) { for (let k = run.end - 1; k >= run.start; k--) visOrder.push(k); } else { for (let k = run.start; k < run.end; k++) visOrder.push(k); } }\n"
        "    const cells = new Array(n);\n"
        "    let rawTotalLen = 0;\n"
        "    const advs = new Array(n);\n"
        "    for (let i = 0; i < n; i++) {\n"
        "      const cfs = (G._effSvgPropNum(chars[i].el, 'font-size', fs * _txtZoom) || (fs * _txtZoom)) / _txtZoom;\n"
        "      advs[i] = vert ? (_isCombMark(chars[i].ch) ? 0 : cfs + ((G._effSvgPropNum(chars[i].el, 'letter-spacing', lsPx) || 0) / _txtZoom)) : charAdv(chars[i].ch, cfs, chars[i].el);\n";
    static constexpr std::string_view kSvgTextAndLinkJs1_p2 =
        "      rawTotalLen += advs[i];\n"
        "    }\n"
        "    const tlAttr = G._parseLen(rootText.getAttribute && rootText.getAttribute('textLength'));\n"
        "    const targetTL = (tlAttr && tlAttr.val > 0) ? G._lenToPx(tlAttr.val, tlAttr.unitType, rootText, vert ? 'y' : 'x', tlAttr.unitStr) : 0;\n"
        "    const lenAdj = String((rootText.getAttribute && rootText.getAttribute('lengthAdjust')) || 'spacing');\n"
        "    let extraGap = 0, glyphScale = 1;\n"
        "    if (targetTL > 0 && rawTotalLen > 0) {\n"
        "      if (lenAdj === 'spacingAndGlyphs') { glyphScale = targetTL / rawTotalLen; }\n"
        "      else if (n > 1) { extraGap = (targetTL - rawTotalLen) / (n - 1); }\n"
        "    }\n"
        "    const totalLen = (targetTL > 0 && rawTotalLen > 0 && lenAdj === 'spacingAndGlyphs') ? targetTL : rawTotalLen;\n"
        "    const anchorSpan = (targetTL > 0 && rawTotalLen > 0) ? targetTL : rawTotalLen;\n"
        "    const hasPerCharPos = ax.some((v, idx) => idx > 0 && v !== null) || ay.some((v, idx) => idx > 0 && v !== null) || adx.some(v => v !== 0) || ady.some(v => v !== 0) || chars.some(c => c.tp !== null);\n"
        "    const x0 = ax[0] !== null ? ax[0] : 0, y0 = ay[0] !== null ? ay[0] : 0;\n"
        "    let anchorOff = 0;\n"
        "    if (anchor === 'middle') anchorOff = -anchorSpan * 0.5;\n"
        "    else if ((anchor === 'end' && !baseRtl) || (anchor === 'start' && baseRtl)) anchorOff = -anchorSpan;\n"
        "    const tpState = new WeakMap();\n"
        "    const getTpInfo = (tp) => {\n"
        "      if (tpState.has(tp)) return tpState.get(tp);\n"
        "      const geom = _resolveTextPathGeom(tp);\n"
        "      let tot = 0; if (geom && geom.path.segs) for (const sg of geom.path.segs) tot += G._segLen(sg);\n"
        "      const soRaw = G._parseLen(tp.getAttribute && tp.getAttribute('startOffset'));\n"
        "      let so = 0;\n"
        "      if (soRaw) {\n"
        "        if (soRaw.unitType === 2) so = tot * (soRaw.val / 100);\n"
        "        else { so = G._lenToPx(soRaw.val, soRaw.unitType, tp, 'x', soRaw.unitStr); if (geom && geom.pathLength > 0 && tot > 0) so = so * (tot / geom.pathLength); }\n"
        "      }\n"
        "      const info = { geom, tot, cursor: so };\n"
        "      tpState.set(tp, info); return info;\n"
        "    };\n"
        "    let penX = x0 + (vert ? 0 : anchorOff), penY = y0 + (vert ? anchorOff : 0);\n"
        "    const order = (hasPerCharPos || vert) ? Array.from({ length: n }, (_, k) => k) : visOrder;\n"
        "    if (hasPerCharPos || vert) { penX = x0; penY = y0; }\n"
        "    for (let oi = 0; oi < order.length; oi++) {\n"
        "      const i = order[oi];\n"
        "      const cObj = chars[i];\n"
        "      const cfs = (G._effSvgPropNum(cObj.el, 'font-size', fs * _txtZoom) || (fs * _txtZoom)) / _txtZoom;\n"
        "      const adv = advs[i] * glyphScale;\n"
        "      if (_isCombMark(cObj.ch) && i > 0 && cells[i - 1]) {\n"
        "        cells[i] = Object.assign({}, cells[i - 1], { adv: 0 });\n"
        "        continue;\n"
        "      }\n"
        "      if (cObj.tp) {\n"
        "        const info = getTpInfo(cObj.tp);\n"
        "        if (info.geom) {\n"
        "          const midD = info.cursor + adv * 0.5;\n"
        "          const ev = _evalPathAtDist(info.geom.path, midD, info.geom.mat);\n"
        "          const rx = ev ? ev.x : 0, ry = ev ? ev.y : 0, ux = ev ? ev.ux : 1, uy = ev ? ev.uy : 0;\n"
        "          const sx = rx - ux * adv * 0.5, sy = ry - uy * adv * 0.5;\n"
        "          const ex = rx + ux * adv * 0.5, ey = ry + uy * adv * 0.5;\n"
        "          const rot = ((ev ? ev.deg : 0) + (arot[i] || 0));\n"
        "          const offPath = (info.tot > 0 && (midD < 0 || midD > info.tot));\n"
        "          cells[i] = { x: Math.min(sx, ex), y: Math.min(sy, ey) - cfs * ASCENT_RATIO, w: Math.max(Math.abs(ex - sx), adv), h: cfs, sx, sy, ex, ey, adv, rot, offPath, owner: cObj.el };\n"
        "          info.cursor += adv + extraGap;\n"
        "          continue;\n"
        "        }\n"
        "      }\n"
        "      if (hasPerCharPos || vert) {\n"
        "        if (ax[i] !== null) penX = ax[i];\n"
        "        if (ay[i] !== null) penY = ay[i];\n"
        "        if (adx[i]) penX += adx[i];\n"
        "        if (ady[i]) penY += ady[i];\n"
        "      }\n"
        "      const defRot = isSidewaysLr ? -90 : ((isSidewaysRl || (vert && textOrient === 'sideways')) ? 90 : 0);\n"
        "      const rot = arot[i] !== null ? arot[i] : defRot;\n"
        "      const rtl = dirs[i] === 1;\n"
        "      if (isSidewaysLr) {\n"
        "        cells[i] = { x: penX - cfs * ASCENT_RATIO, y: penY - adv, w: cfs, h: adv, sx: penX, sy: penY, ex: penX, ey: penY - adv, adv, rot, owner: cObj.el };\n"
        "        penY -= (adv + extraGap);\n"
        "      } else if (vert) {\n"
        "        const bx = isSidewaysRl ? (penX - cfs * (1 - ASCENT_RATIO)) : (penX - cfs * 0.5);\n"
        "        cells[i] = { x: bx, y: penY, w: cfs, h: adv, sx: penX, sy: penY, ex: penX, ey: penY + adv, adv, rot, owner: cObj.el };\n"
        "        penY += (adv + extraGap);\n"
        "      } else {\n"
        "        const rad = rot * Math.PI / 180;\n"
        "        const ex = penX + Math.cos(rad) * adv, ey = penY + Math.sin(rad) * adv;\n"
        "        const db = String(G._effSvgProp(cObj.el, 'dominant-baseline', 'auto') || 'auto').toLowerCase();\n"
        "        let ascF = ASCENT_RATIO;\n"
        "        if (db === 'hanging') ascF = 0.16;\n"
        "        else if (db === 'text-top' || db === 'text-before-edge') ascF = 0;\n"
        "        else if (db === 'central' || db === 'middle') ascF = 0.5;\n"
        "        else if (db === 'text-bottom' || db === 'text-after-edge') ascF = 1.0;\n"
        "        else if (db === 'mathematical') ascF = 0.35;\n"
        "        cells[i] = { x: penX, y: penY - cfs * ascF, w: adv, h: cfs, sx: rtl ? ex : penX, sy: penY, ex: rtl ? penX : ex, ey: ey, adv, rot, owner: cObj.el };\n"
        "        penX += (adv + extraGap);\n"
        "      }\n"
        "    }\n"
        "    const subCells = (el === rootText) ? cells : [];\n"
        "    const subChars = (el === rootText) ? chars : [];\n"
        "    let subLen = 0;\n"
        "    if (el !== rootText) {\n"
        "      for (let i = 0; i < n; i++) {\n"
        "        if (_isDescOrSelf(chars[i].el, el)) { subCells.push(cells[i]); subChars.push(chars[i]); subLen += cells[i].adv; }\n"
        "      }\n"
        "    } else { subLen = totalLen; }\n"
        "    let bx0 = Infinity, by0 = Infinity, bx1 = -Infinity, by1 = -Infinity;\n"
        "    for (const c of subCells) {\n"
        "      if (c.x < bx0) bx0 = c.x; if (c.y < by0) by0 = c.y;\n"
        "      if (c.x + c.w > bx1) bx1 = c.x + c.w; if (c.y + c.h > by1) by1 = c.y + c.h;\n"
        "    }\n"
        "    return { cells: subCells, chars: subChars, bbox: Number.isFinite(bx0) ? new DOMRect(bx0, by0, bx1 - bx0, by1 - by0) : new DOMRect(0,0,0,0), totalLen: subLen };\n"
        "  };\n"
        "  G._layoutSvgText = _layoutSvgText;\n"
        "  /* SVG 2 §15.2 href vs xlink:href priority helpers */\n"
        "  G._readSvgHref = (el) => {\n"
        "    if (el.hasAttributeNS ? el.hasAttributeNS(null, 'href') : el.hasAttribute('href')) return el.getAttributeNS ? (el.getAttributeNS(null, 'href') || '') : (el.getAttribute('href') || '');\n"
        "    if (el.hasAttributeNS && el.hasAttributeNS(XLINK_NS, 'href')) return el.getAttributeNS(XLINK_NS, 'href') || '';\n"
        "    return '';\n"
        "  };\n"
        "  G._writeSvgHref = (el, val) => {\n"
        "    const s = String(val);\n"
        "    const hasPlain = el.hasAttributeNS ? el.hasAttributeNS(null, 'href') : el.hasAttribute('href');\n"
        "    const hasXlink = !!(el.hasAttributeNS && el.hasAttributeNS(XLINK_NS, 'href'));\n"
        "    if (!hasPlain && hasXlink) { el.setAttributeNS(XLINK_NS, 'xlink:href', s); return; }\n"
        "    if (el.setAttributeNS) el.setAttributeNS(null, 'href', s); else el.setAttribute('href', s);\n"
        "  };\n"
        "  G._resolveSvgBase = (el) => {\n"
        "    const d = (el && el.ownerDocument) || globalThis.document;\n"
        "    const docU = (d && d.URL) ? String(d.URL) : (globalThis._gravityCurHref ? globalThis._gravityCurHref() : 'about:blank');\n"
        "    if (d && d.querySelector) {\n"
        "      const b = d.querySelector('base[href]');\n"
        "      if (b) { const rb = b.getAttribute('href'); if (rb !== null) { try { return new URL(rb, docU).href; } catch(_){} } }\n"
        "    }\n"
        "    return docU;\n"
        "  };\n"
        "})();\n";
    std::string text_link_src;
    text_link_src.reserve(kSvgTextAndLinkJs0.size() + kSvgTextAndLinkJs1.size() + kSvgTextAndLinkJs1_p2.size());
    text_link_src.append(kSvgTextAndLinkJs0);
    text_link_src.append(kSvgTextAndLinkJs1);
    text_link_src.append(kSvgTextAndLinkJs1_p2);
    eval_boot_script(vm, text_link_src, "<gravity-svg-text-link>");

    static constexpr std::string_view kSvgClassesPart1 =
        "(function(){\n"
        "  const G = globalThis.__gSvg, SVG_NS = G.SVG_NS, XLINK_NS = G.XLINK_NS;\n"
        "  const _setConst = G._setConst, _fmtN = G._fmtN;\n"
        "  const _cache = new WeakMap();\n"
        "  const _cached = (el, key, mk) => {\n"
        "    let m = _cache.get(el); if (!m) { m = Object.create(null); _cache.set(el, m); }\n"
        "    return m[key] || (m[key] = mk());\n"
        "  };\n"
        "  const _defAnimLen = (proto, prop, attr, initialStr, nonNeg, axis) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'L:' + prop, () => new SVGAnimatedLength(\n"
        "        new SVGLength({ el: this, attr, initialStr, nonNeg, axis, readOnly: false }),\n"
        "        new SVGLength({ el: this, attr, initialStr, nonNeg, axis, readOnly: true })\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _parseSingleNum = (raw, initVal, allowPct) => {\n"
        "    if (raw === null || raw === undefined) return initVal;\n"
        "    const s = String(raw).trim();\n"
        "    const m = s.match(/^([+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?)(%)?$/i);\n"
        "    if (!m || (m[2] && !allowPct)) return initVal;\n"
        "    const v = parseFloat(m[1]);\n"
        "    if (!Number.isFinite(v)) return initVal;\n"
        "    return m[2] ? (v / 100) : v;\n"
        "  };\n"
        "  const _defAnimNum = (proto, prop, attr, initVal = 0, allowPct = false) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'N:' + prop, () => new SVGAnimatedNumber(\n"
        "        () => _parseSingleNum(this.getAttribute(attr), initVal, allowPct),\n"
        "        v => this.setAttribute(attr, _fmtN(v)),\n"
        "        () => { const av = G._smilEvalAttr ? G._smilEvalAttr(this, attr) : undefined; return av !== undefined ? _parseSingleNum(av, initVal, allowPct) : _parseSingleNum(this.getAttribute(attr), initVal, allowPct); }\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _parseNumPair = (raw, initX, initY) => {\n"
        "    if (raw === null || raw === undefined) return [initX, initY];\n"
        "    const s = String(raw).trim(); if (!s) return [initX, initY];\n"
        "    const ps = s.split(/[\\s,]+/);\n"
        "    if (ps.length < 1 || ps.length > 2) return [initX, initY];\n"
        "    const a = _parseSingleNum(ps[0], NaN, false);\n"
        "    const b = ps.length === 2 ? _parseSingleNum(ps[1], NaN, false) : a;\n"
        "    return (Number.isFinite(a) && Number.isFinite(b)) ? [a, b] : [initX, initY];\n"
        "  };\n"
        "  const _defAnimNumPair = (proto, propX, propY, attr, initX = 0, initY = initX) => {\n"
        "    Object.defineProperty(proto, propX, { get(){\n"
        "      return _cached(this, 'NX:' + propX, () => new SVGAnimatedNumber(\n"
        "        () => _parseNumPair(this.getAttribute(attr), initX, initY)[0],\n"
        "        v => { const cur = _parseNumPair(this.getAttribute(attr), initX, initY); this.setAttribute(attr, _fmtN(v) + ' ' + _fmtN(cur[1])); }\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "    Object.defineProperty(proto, propY, { get(){\n"
        "      return _cached(this, 'NY:' + propY, () => new SVGAnimatedNumber(\n"
        "        () => _parseNumPair(this.getAttribute(attr), initX, initY)[1],\n"
        "        v => { const cur = _parseNumPair(this.getAttribute(attr), initX, initY); this.setAttribute(attr, _fmtN(cur[0]) + ' ' + _fmtN(v)); }\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimInt = (proto, prop, attr, initVal = 0) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'I:' + prop, () => new SVGAnimatedInteger(\n"
        "        () => { const raw = this.getAttribute(attr); if (raw === null) return initVal; const m = String(raw).trim().match(/^[+-]?\\d+$/); return m ? parseInt(m[0], 10) : initVal; },\n"
        "        v => this.setAttribute(attr, String(v | 0))\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _parseIntPair = (raw, initX, initY) => {\n"
        "    if (raw === null || raw === undefined) return [initX, initY];\n"
        "    const s = String(raw).trim(); if (!s) return [initX, initY];\n"
        "    const ps = s.split(/[\\s,]+/);\n"
        "    if (ps.length < 1 || ps.length > 2) return [initX, initY];\n"
        "    if (!/^[+-]?\\d+$/.test(ps[0])) return [initX, initY];\n"
        "    const a = parseInt(ps[0], 10);\n"
        "    let b = a;\n"
        "    if (ps.length === 2) { if (!/^[+-]?\\d+$/.test(ps[1])) return [initX, initY]; b = parseInt(ps[1], 10); }\n"
        "    if (a <= 0 || b <= 0) return [initX, initY];\n"
        "    return [a, b];\n"
        "  };\n"
        "  const _defAnimIntPair = (proto, propX, propY, attr, initX = 0, initY = initX) => {\n"
        "    Object.defineProperty(proto, propX, { get(){\n"
        "      return _cached(this, 'IX:' + propX, () => new SVGAnimatedInteger(\n"
        "        () => { const raw = this.getAttribute(attr); if (raw === null) return initX; const ps = String(raw).trim().split(/[\\s,]+/); if (ps.length >= 1 && ps.length <= 2 && /^[+-]?\\d+$/.test(ps[0]) && (ps.length === 1 || /^[+-]?\\d+$/.test(ps[1]))) { const a = parseInt(ps[0], 10); return a; } return initX; },\n"
        "        v => { const cur = _parseIntPair(this.getAttribute(attr), initX, initY); this.setAttribute(attr, String(v | 0) + ' ' + String(cur[1])); }\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "    Object.defineProperty(proto, propY, { get(){\n"
        "      return _cached(this, 'IY:' + propY, () => new SVGAnimatedInteger(\n"
        "        () => { const raw = this.getAttribute(attr); if (raw === null) return initY; const ps = String(raw).trim().split(/[\\s,]+/); if (ps.length >= 1 && ps.length <= 2 && /^[+-]?\\d+$/.test(ps[0]) && (ps.length === 1 || /^[+-]?\\d+$/.test(ps[1]))) { return parseInt(ps.length === 2 ? ps[1] : ps[0], 10); } return initY; },\n"
        "        v => { const cur = _parseIntPair(this.getAttribute(attr), initX, initY); this.setAttribute(attr, String(cur[0]) + ' ' + String(v | 0)); }\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimBool = (proto, prop, attr, initVal = false) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'B:' + prop, () => new SVGAnimatedBoolean(\n"
        "        () => { const raw = this.getAttribute(attr); if (raw === null) return initVal; const s = String(raw).trim(); return s === 'true' ? true : (s === 'false' ? false : initVal); },\n"
        "        v => this.setAttribute(attr, v ? 'true' : 'false')\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimStr = (proto, prop, attr) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'S:' + prop, () => new SVGAnimatedString(\n"
        "        () => this.getAttribute(attr) || '',\n"
        "        v => this.setAttribute(attr, String(v))\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimHref = (proto) => {\n"
        "    Object.defineProperty(proto, 'href', { get(){\n"
        "      return _cached(this, 'S:href', () => new SVGAnimatedString(\n"
        "        () => G._readSvgHref(this),\n"
        "        v => G._writeSvgHref(this, v)\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimEnum = (proto, prop, attr, map, initCode) => {\n"
        "    const rev = Object.create(null); for (const [k, v] of Object.entries(map)) rev[v] = k;\n"
        "    const parseEnum = (raw) => { if (raw === null || raw === undefined) return initCode; const s = String(raw).trim(); return Object.prototype.hasOwnProperty.call(map, s) ? map[s] : initCode; };\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'E:' + prop, () => new SVGAnimatedEnumeration(\n"
        "        () => parseEnum(this.getAttribute(attr)),\n"
        "        v => { if (!Object.prototype.hasOwnProperty.call(rev, v)) throw new TypeError('Invalid enum value'); this.setAttribute(attr, rev[v]); },\n"
        "        () => { const av = G._smilEvalAttr ? G._smilEvalAttr(this, attr) : undefined; return av !== undefined ? parseEnum(av) : parseEnum(this.getAttribute(attr)); }\n"
        "      ));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimXfList = (proto, prop, attr) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'X:' + prop, () => new SVGAnimatedTransformList(new SVGTransformList(this, attr, false), new SVGTransformList(this, attr, true)));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimLenList = (proto, prop, attr) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'LL:' + prop, () => new SVGAnimatedLengthList(new SVGLengthList(this, attr, false), new SVGLengthList(this, attr, true)));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defAnimNumList = (proto, prop, attr) => {\n"
        "    Object.defineProperty(proto, prop, { get(){\n"
        "      return _cached(this, 'NL:' + prop, () => new SVGAnimatedNumberList(new SVGNumberList(this, attr, false), new SVGNumberList(this, attr, true)));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defFitToViewBox = (proto) => {\n"
        "    Object.defineProperty(proto, 'viewBox', { get(){\n"
        "      return _cached(this, 'VB', () => {\n"
        "        const mkR = (ro) => {\n"
        "          const rd = () => { const a = (this.getAttribute('viewBox')||'').trim().split(/[\\s,]+/).map(Number); return (a.length===4 && a.every(Number.isFinite) && a[2]>=0 && a[3]>=0) ? a : [0,0,0,0]; };\n"
        "          const wr = (i, v) => { if (ro) throw new DOMException('NoModificationAllowedError','NoModificationAllowedError'); const a = rd(); a[i] = Number(v); this.setAttribute('viewBox', a.join(' ')); };\n"
        "          const r = new SVGRect();\n"
        "          Object.defineProperties(r, {\n"
        "            x: { get(){ return rd()[0]; }, set(v){ wr(0,v); }, enumerable:true, configurable:true },\n"
        "            y: { get(){ return rd()[1]; }, set(v){ wr(1,v); }, enumerable:true, configurable:true },\n"
        "            width: { get(){ return rd()[2]; }, set(v){ wr(2,v); }, enumerable:true, configurable:true },\n"
        "            height: { get(){ return rd()[3]; }, set(v){ wr(3,v); }, enumerable:true, configurable:true }\n"
        "          });\n"
        "          return r;\n"
        "        };\n"
        "        return new SVGAnimatedRect(mkR(false), mkR(true));\n"
        "      });\n"
        "    }, enumerable: true, configurable: true });\n"
        "    Object.defineProperty(proto, 'preserveAspectRatio', { get(){\n"
        "      return _cached(this, 'PAR', () => new SVGAnimatedPreserveAspectRatio(new SVGPreserveAspectRatio(this, false), new SVGPreserveAspectRatio(this, true)));\n"
        "    }, enumerable: true, configurable: true });\n"
        "  };\n"
        "  const _defFilterStd = (proto) => {\n"
        "    _defAnimLen(proto, 'x', 'x', '0%', false, 'x'); _defAnimLen(proto, 'y', 'y', '0%', false, 'y');\n"
        "    _defAnimLen(proto, 'width', 'width', '100%', true, 'x'); _defAnimLen(proto, 'height', 'height', '100%', true, 'y');\n"
        "    _defAnimStr(proto, 'result', 'result');\n"
        "  };\n"
        "  G._cached = _cached; G._defAnimLen = _defAnimLen; G._defAnimNum = _defAnimNum; G._defAnimNumPair = _defAnimNumPair;\n"
        "  G._defAnimInt = _defAnimInt; G._defAnimIntPair = _defAnimIntPair; G._defAnimBool = _defAnimBool; G._defAnimStr = _defAnimStr; G._defAnimHref = _defAnimHref;\n"
        "  G._defAnimEnum = _defAnimEnum; G._defAnimXfList = _defAnimXfList; G._defAnimLenList = _defAnimLenList;\n"
        "  G._defAnimNumList = _defAnimNumList; G._defFitToViewBox = _defFitToViewBox; G._defFilterStd = _defFilterStd;\n"
        "})();\n";
    eval_boot_script(vm, kSvgClassesPart1, "<gravity-svg-classes-1>");

    static constexpr std::string_view kSvgClassesPart2a =
        "(function(){\n"
        "  const G = globalThis.__gSvg, SVG_NS = G.SVG_NS, XLINK_NS = G.XLINK_NS, _setConst = G._setConst;\n"
        "  const SE = globalThis.SVGElement;\n"
        "  const VALID_REF_POLICIES = new Set(['','no-referrer','no-referrer-when-downgrade','same-origin','origin','strict-origin','origin-when-cross-origin','strict-origin-when-cross-origin','unsafe-url']);\n"
        "  const _defRefPolicy = (proto) => {\n"
        "    Object.defineProperty(proto, 'referrerPolicy', {\n"
        "      get(){ const v = String((this.getAttribute && this.getAttribute('referrerpolicy')) || '').toLowerCase(); return VALID_REF_POLICIES.has(v) ? v : ''; },\n"
        "      set(v){ this.setAttribute('referrerpolicy', String(v)); },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "  };\n"
        "  G._defRefPolicy = _defRefPolicy;\n"
        "  if (typeof globalThis.DOMStringMap !== 'function') {\n"
        "    class DOMStringMap {}\n"
        "    Object.defineProperty(DOMStringMap.prototype, Symbol.toStringTag, { value: 'DOMStringMap', configurable: true });\n"
        "    globalThis.DOMStringMap = DOMStringMap;\n"
        "    const _ep = globalThis.Element && globalThis.Element.prototype;\n"
        "    const _dsDesc = _ep && Object.getOwnPropertyDescriptor(_ep, 'dataset');\n"
        "    if (_dsDesc && _dsDesc.get && _dsDesc.configurable) {\n"
        "      const _origDs = _dsDesc.get;\n"
        "      const _toKebab = p => String(p).replace(/[A-Z]/g, m => '-' + m.toLowerCase());\n"
        "      Object.defineProperty(_ep, 'dataset', {\n"
        "        get(){\n"
        "          const el = this, base = _origDs.call(this);\n"
        "          return new Proxy(Object.create(DOMStringMap.prototype), {\n"
        "            get(_, p){ if (typeof p === 'symbol') return undefined; if (/-[a-z]/.test(String(p))) return undefined; const a = 'data-' + _toKebab(p); return el.hasAttribute(a) ? el.getAttribute(a) : undefined; },\n"
        "            set(_, p, v){ base[p] = v; return true; },\n"
        "            has(_, p){ return p in base; },\n"
        "            deleteProperty(_, p){ return delete base[p]; },\n"
        "            ownKeys(){ return Reflect.ownKeys(base); },\n"
        "            getOwnPropertyDescriptor(_, p){ return Object.getOwnPropertyDescriptor(base, p); }\n"
        "          });\n"
        "        }, enumerable: true, configurable: true\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  Object.defineProperty(SE.prototype, 'ownerSVGElement', { get(){ let p = this.parentElement; while (p && p.namespaceURI === SVG_NS) { const lt = String(p.localName||'').toLowerCase(); if (lt === 'foreignobject') return null; if (lt === 'svg') return G._upgradeSvgNode ? G._upgradeSvgNode(p) : p; p = p.parentElement; } return null; }, enumerable: true, configurable: true });\n"
        "  Object.defineProperty(SE.prototype, 'viewportElement', { get(){ let p = this.parentElement; while (p && p.namespaceURI === SVG_NS) { const t = String(p.localName||'').toLowerCase(); if (t === 'svg' || t === 'pattern' || t === 'marker') return G._upgradeSvgNode ? G._upgradeSvgNode(p) : p; p = p.parentElement; } return null; }, enumerable: true, configurable: true });\n"
        "  G._defAnimStr(SE.prototype, 'className', 'class');\n"
        "  const _SVG_NON_RENDERED = new Set(['defs','clippath','mask','pattern','marker','symbol','lineargradient','radialgradient','filter','title','desc','metadata','style','script']);\n"
        "  const _origSvgGbcr = globalThis.Element && globalThis.Element.prototype && globalThis.Element.prototype.getBoundingClientRect;\n"
        "  class SVGGraphicsElement extends SE {\n"
        "    getBBox(opts){ return G._getBBox(this, opts); }\n"
        "    getCTM(){ return G._getCTM(this, false); }\n"
        "    getScreenCTM(){ return G._getCTM(this, true); }\n"
        "    getBoundingClientRect(){\n"
        "      const r = _origSvgGbcr ? _origSvgGbcr.call(this) : new DOMRect(0, 0, 0, 0);\n"
        "      const t = String(this.localName || '').toLowerCase();\n"
        "      if (t !== 'svg' && r && r.width === 0 && r.height === 0 && this.isConnected !== false) {\n"
        "        for (let cur = this; cur && cur.nodeType === 1 && cur.namespaceURI === SVG_NS; cur = cur.parentElement) {\n"
        "          const ct = String(cur.localName || '').toLowerCase();\n"
        "          if (_SVG_NON_RENDERED.has(ct)) return r;\n"
        "          const dAttr = String((cur.getAttribute && cur.getAttribute('display')) || '').trim().toLowerCase();\n"
        "          const dInl = (cur.style && cur.style.getPropertyValue) ? String(cur.style.getPropertyValue('display') || '').trim().toLowerCase() : '';\n"
        "          if (dAttr === 'none' || dInl === 'none') return r;\n"
        "        }\n"
        "        const bb = G._getBBox(this);\n"
        "        if (bb && (bb.width > 0 || bb.height > 0)) {\n"
        "          const ctm = G._getCTM(this, true);\n"
        "          let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;\n"
        "          for (const [cx, cy] of [[bb.x,bb.y],[bb.x+bb.width,bb.y],[bb.x,bb.y+bb.height],[bb.x+bb.width,bb.y+bb.height]]) {\n"
        "            const p = ctm.transformPoint({ x: cx, y: cy });\n"
        "            if (p.x < x0) x0 = p.x; if (p.x > x1) x1 = p.x; if (p.y < y0) y0 = p.y; if (p.y > y1) y1 = p.y;\n"
        "          }\n"
        "          if (Number.isFinite(x0)) return new DOMRect(x0, y0, x1 - x0, y1 - y0);\n"
        "        }\n"
        "      }\n"
        "      return r;\n"
        "    }\n"
        "  }\n"
        "  G._defAnimXfList(SVGGraphicsElement.prototype, 'transform', 'transform');\n"
        "  Object.defineProperty(SVGGraphicsElement.prototype, 'requiredExtensions', { get(){ return G._cached(this, 'SL:reqExt', () => new SVGStringList(this, 'requiredExtensions', false, ' ')); }, enumerable:true, configurable:true });\n"
        "  Object.defineProperty(SVGGraphicsElement.prototype, 'systemLanguage', { get(){ return G._cached(this, 'SL:sysLang', () => new SVGStringList(this, 'systemLanguage', false, ',')); }, enumerable:true, configurable:true });\n"
        "  class SVGGeometryElement extends SVGGraphicsElement {\n"
        "    getTotalLength(){\n"
        "      const p = G._shapeToPath(this); let tot = 0;\n"
        "      for (const s of p.segs) tot += G._segLen(s);\n"
        "      return Math.fround(tot);\n"
        "    }\n"
        "    getPointAtLength(dist){\n"
        "      const p = G._shapeToPath(this); const d = Number(dist);\n"
        "      if (!p.segs.length) {\n"
        "        if (p.subpaths && p.subpaths.length) return new DOMPoint(p.subpaths[0].sx, p.subpaths[0].sy);\n"
        "        return new DOMPoint(0, 0);\n"
        "      }\n"
        "      let tot = 0; for (const s of p.segs) tot += G._segLen(s);\n"
        "      const target = Math.max(0, Math.min(tot, Number.isFinite(d) ? d : 0));\n"
        "      let acc = 0;\n"
        "      for (const seg of p.segs) {\n"
        "        const sl = G._segLen(seg);\n"
        "        if (acc + sl >= target || seg === p.segs[p.segs.length - 1]) {\n"
        "          const rem = Math.max(0, Math.min(sl, target - acc));\n"
        "          let lo = 0, hi = 1;\n"
        "          if (seg.k === 'L') { const t = sl > 0 ? rem / sl : 0; const pt = G._evalSeg(seg, t); return new DOMPoint(pt[0], pt[1]); }\n"
        "          for (let it = 0; it < 20; it++) { const mid = (lo + hi) * 0.5; if (G._segLenRange(seg, 0, mid) < rem) lo = mid; else hi = mid; }\n"
        "          const pt = G._evalSeg(seg, (lo + hi) * 0.5); return new DOMPoint(pt[0], pt[1]);\n"
        "        }\n"
        "        acc += sl;\n"
        "      }\n"
        "      return new DOMPoint(0, 0);\n"
        "    }\n"
        "    isPointInFill(pt = {}){\n"
        "      const p = pt || {}; const x = Number(p.x || 0), y = Number(p.y || 0);\n"
        "      if (!Number.isFinite(x) || !Number.isFinite(y)) return false;\n"
        "      const evenOdd = G._effSvgProp(this, 'fill-rule', 'nonzero').toLowerCase() === 'evenodd';\n"
        "      return G._pointInFill(G._shapeToPath(this), x, y, evenOdd);\n"
        "    }\n"
        "    isPointInStroke(pt = {}){\n"
        "      const p = pt || {}; const x = Number(p.x || 0), y = Number(p.y || 0);\n"
        "      if (!Number.isFinite(x) || !Number.isFinite(y)) return false;\n"
        "      return G._pointInStroke(this, G._shapeToPath(this), x, y);\n"
        "    }\n"
        "  }\n"
        "  G._defAnimNum(SVGGeometryElement.prototype, 'pathLength', 'pathLength', 0);\n"
        "  const PATH_CMD_ARITY = { M:2, m:2, L:2, l:2, H:1, h:1, V:1, v:1, C:6, c:6, S:4, s:4, Q:4, q:4, T:2, t:2, A:7, a:7, Z:0, z:0 };\n"
        "  class SVGPathElement extends SVGGeometryElement {\n"
        "    getPathData(settings){\n"
        "      const rawD = this.getAttribute('d');\n"
        "      if (!rawD) return [];\n"
        "      const parsed = G._parsePathData(rawD);\n"
        "      if (settings && settings.normalize) return G._normalizePathData(parsed);\n"
        "      return parsed.rawSegs.map(r => ({ type: r.type, values: r.values.slice() }));\n"
        "    }\n"
        "    setPathData(pathData){\n"
        "      if (!pathData || typeof pathData[Symbol.iterator] !== 'function') throw new TypeError('pathData must be iterable');\n"
        "      const parts = [];\n"
        "      let first = true;\n"
        "      for (const seg of pathData) {\n"
        "        if (!seg || typeof seg !== 'object') break;\n"
        "        const t = String(seg.type);\n"
        "        if (!Object.prototype.hasOwnProperty.call(PATH_CMD_ARITY, t)) break;\n"
        "        if (first && t !== 'M' && t !== 'm') break;\n"
        "        first = false;\n"
        "        const expLen = PATH_CMD_ARITY[t];\n"
        "        const vals = seg.values;\n"
        "        if (!vals || typeof vals[Symbol.iterator] !== 'function') break;\n"
        "        const arr = Array.from(vals, Number);\n"
        "        if (arr.length !== expLen) break;\n"
        "        if (arr.some(v => !Number.isFinite(v))) break;\n"
        "        if ((t === 'A' || t === 'a') && !((arr[3] === 0 || arr[3] === 1) && (arr[4] === 0 || arr[4] === 1))) break;\n"
        "        const outCmd = (t === 'z') ? 'Z' : t;\n"
        "        if (expLen === 0) parts.push(outCmd);\n"
        "        else parts.push(outCmd + ' ' + arr.map(v => G._fmtN(Object.is(v, -0) ? 0 : v)).join(' '));\n"
        "      }\n"
        "      if (parts.length === 0) this.removeAttribute('d');\n"
        "      else this.setAttribute('d', parts.join(' '));\n"
        "    }\n"
        "    getPathSegmentAtLength(dist){\n"
        "      if (arguments.length < 1) throw new TypeError('getPathSegmentAtLength requires 1 argument');\n"
        "      const d = Number(dist);\n"
        "      if (!Number.isFinite(d)) throw new TypeError('Non-finite distance');\n"
        "      const rawD = this.getAttribute('d');\n"
        "      if (!rawD) return null;\n"
        "      const p = G._parsePathData(rawD);\n"
        "      if (!p.rawSegs || p.rawSegs.length === 0) return null;\n"
        "      if (d <= 0 || p.segs.length === 0) {\n"
        "        const first = p.rawSegs[0];\n"
        "        return { type: first.type, values: first.values.slice() };\n"
        "      }\n"
        "      let acc = 0, lastRawIdx = 0;\n"
        "      for (let i = 0; i < p.segs.length; i++) {\n"
        "        const seg = p.segs[i];\n"
        "        const sl = G._segLen(seg);\n"
        "        lastRawIdx = seg.rawIdx;\n"
        "        if (sl > 0 && d <= acc + sl) {\n"
        "          const r = p.rawSegs[seg.rawIdx];\n"
        "          return { type: r.type, values: r.values.slice() };\n"
        "        }\n"
        "        acc += sl;\n"
        "      }\n"
        "      const last = p.rawSegs[lastRawIdx] || p.rawSegs[p.rawSegs.length - 1];\n"
        "      return { type: last.type, values: last.values.slice() };\n"
        "    }\n"
        "  }\n";
    static constexpr std::string_view kSvgClassesPart2b =
        "  class SVGRectElement extends SVGGeometryElement {}\n"
        "  G._defAnimLen(SVGRectElement.prototype,'x','x','0',false,'x'); G._defAnimLen(SVGRectElement.prototype,'y','y','0',false,'y');\n"
        "  G._defAnimLen(SVGRectElement.prototype,'width','width','0',true,'x'); G._defAnimLen(SVGRectElement.prototype,'height','height','0',true,'y');\n"
        "  G._defAnimLen(SVGRectElement.prototype,'rx','rx','0',true,'x'); G._defAnimLen(SVGRectElement.prototype,'ry','ry','0',true,'y');\n"
        "  class SVGCircleElement extends SVGGeometryElement {}\n"
        "  G._defAnimLen(SVGCircleElement.prototype,'cx','cx','0',false,'x'); G._defAnimLen(SVGCircleElement.prototype,'cy','cy','0',false,'y');\n"
        "  G._defAnimLen(SVGCircleElement.prototype,'r','r','0',true,'xy');\n"
        "  class SVGEllipseElement extends SVGGeometryElement {}\n"
        "  G._defAnimLen(SVGEllipseElement.prototype,'cx','cx','0',false,'x'); G._defAnimLen(SVGEllipseElement.prototype,'cy','cy','0',false,'y');\n"
        "  G._defAnimLen(SVGEllipseElement.prototype,'rx','rx','0',true,'x'); G._defAnimLen(SVGEllipseElement.prototype,'ry','ry','0',true,'y');\n"
        "  class SVGLineElement extends SVGGeometryElement {}\n"
        "  G._defAnimLen(SVGLineElement.prototype,'x1','x1','0',false,'x'); G._defAnimLen(SVGLineElement.prototype,'y1','y1','0',false,'y');\n"
        "  G._defAnimLen(SVGLineElement.prototype,'x2','x2','0',false,'x'); G._defAnimLen(SVGLineElement.prototype,'y2','y2','0',false,'y');\n"
        "  const _defPolyPts = (proto) => {\n"
        "    Object.defineProperty(proto, 'points', { get(){ return G._cached(this, 'PL:b', () => new SVGPointList(this, 'points', false)); }, enumerable:true, configurable:true });\n"
        "    Object.defineProperty(proto, 'animatedPoints', { get(){ return G._cached(this, 'PL:a', () => new SVGPointList(this, 'points', true)); }, enumerable:true, configurable:true });\n"
        "  };\n"
        "  class SVGPolylineElement extends SVGGeometryElement {} _defPolyPts(SVGPolylineElement.prototype);\n"
        "  class SVGPolygonElement extends SVGGeometryElement {} _defPolyPts(SVGPolygonElement.prototype);\n"
        "  class SVGTextContentElement extends SVGGraphicsElement {\n"
        "    getNumberOfChars(){ return G._layoutSvgText(this).cells.length; }\n"
        "    getComputedTextLength(){ return G._layoutSvgText(this).totalLen; }\n"
        "    getSubStringLength(charnum, nchars){\n"
        "      const lay = G._layoutSvgText(this); const n = lay.cells.length;\n"
        "      const s = charnum >>> 0, cnt = nchars >>> 0;\n"
        "      if (s >= n && !(s === 0 && cnt === 0 && n === 0)) throw new DOMException('IndexSizeError','IndexSizeError');\n"
        "      if (cnt === 0) return 0;\n"
        "      const e = Math.min(n, s + cnt); let tot = 0;\n"
        "      for (let i = s; i < e; i++) tot += lay.cells[i].adv;\n"
        "      return tot;\n"
        "    }\n"
        "    getStartPositionOfChar(charnum){\n"
        "      const lay = G._layoutSvgText(this); const i = charnum >>> 0;\n"
        "      if (i >= lay.cells.length) throw new DOMException('IndexSizeError','IndexSizeError');\n"
        "      return new DOMPoint(lay.cells[i].sx, lay.cells[i].sy);\n"
        "    }\n"
        "    getEndPositionOfChar(charnum){\n"
        "      const lay = G._layoutSvgText(this); const i = charnum >>> 0;\n"
        "      if (i >= lay.cells.length) throw new DOMException('IndexSizeError','IndexSizeError');\n"
        "      return new DOMPoint(lay.cells[i].ex, lay.cells[i].ey);\n"
        "    }\n"
        "    getExtentOfChar(charnum){\n"
        "      const lay = G._layoutSvgText(this); const i = charnum >>> 0;\n"
        "      if (i >= lay.cells.length) throw new DOMException('IndexSizeError','IndexSizeError');\n"
        "      const c = lay.cells[i]; return new DOMRect(c.x, c.y, c.w, c.h);\n"
        "    }\n"
        "    getRotationOfChar(charnum){\n"
        "      const lay = G._layoutSvgText(this); const i = charnum >>> 0;\n"
        "      if (i >= lay.cells.length) throw new DOMException('IndexSizeError','IndexSizeError');\n"
        "      return lay.cells[i].rot;\n"
        "    }\n"
        "    getCharNumAtPosition(pt = {}){\n"
        "      const p = pt || {}; const x = Number(p.x || 0), y = Number(p.y || 0);\n"
        "      const lay = G._layoutSvgText(this);\n"
        "      for (let i = lay.cells.length - 1; i >= 0; i--) {\n"
        "        const c = lay.cells[i];\n"
        "        if (c.offPath) continue;\n"
        "        if (x >= c.x && x < c.x + c.w && y >= c.y && y <= c.y + c.h) return i;\n"
        "      }\n"
        "      for (let i = lay.cells.length - 1; i >= 0; i--) {\n"
        "        const c = lay.cells[i];\n"
        "        if (c.offPath) continue;\n"
        "        if (x >= c.x && x <= c.x + c.w && y >= c.y && y <= c.y + c.h) return i;\n"
        "      }\n"
        "      return -1;\n"
        "    }\n"
        "    selectSubString(s, cnt){\n"
        "      const lay = G._layoutSvgText(this); const n = lay.cells.length;\n"
        "      const st = s >>> 0, len = cnt >>> 0;\n"
        "      if (st >= n) throw new DOMException('IndexSizeError','IndexSizeError');\n"
        "      const en = Math.min(n, st + len);\n"
        "      try {\n"
        "        const doc = this.ownerDocument || globalThis.document;\n"
        "        const sel = globalThis.getSelection && globalThis.getSelection();\n"
        "        if (doc && doc.createRange && sel && lay.chars && lay.chars.length >= en && en > st) {\n"
        "          const c0 = lay.chars[st], c1 = lay.chars[en - 1];\n"
        "          const rng = doc.createRange();\n"
        "          rng.setStart(c0.node, c0.offset);\n"
        "          rng.setEnd(c1.node, c1.offset + 1);\n"
        "          sel.removeAllRanges(); sel.addRange(rng);\n"
        "        }\n"
        "      } catch(_){}\n"
        "    }\n"
        "  }\n"
        "  _setConst(SVGTextContentElement, { LENGTHADJUST_UNKNOWN:0, LENGTHADJUST_SPACING:1, LENGTHADJUST_SPACINGANDGLYPHS:2 });\n"
        "  G._defAnimLen(SVGTextContentElement.prototype,'textLength','textLength','0',true,'x');\n"
        "  G._defAnimEnum(SVGTextContentElement.prototype,'lengthAdjust','lengthAdjust',{ spacing:1, spacingAndGlyphs:2 }, 1);\n"
        "  class SVGTextPositioningElement extends SVGTextContentElement {}\n"
        "  G._defAnimLenList(SVGTextPositioningElement.prototype,'x','x'); G._defAnimLenList(SVGTextPositioningElement.prototype,'y','y');\n"
        "  G._defAnimLenList(SVGTextPositioningElement.prototype,'dx','dx'); G._defAnimLenList(SVGTextPositioningElement.prototype,'dy','dy');\n"
        "  G._defAnimNumList(SVGTextPositioningElement.prototype,'rotate','rotate');\n"
        "  class SVGTextElement extends SVGTextPositioningElement {}\n"
        "  class SVGTSpanElement extends SVGTextPositioningElement {}\n"
        "  class SVGTextPathElement extends SVGTextContentElement {}\n"
        "  _setConst(SVGTextPathElement, { TEXTPATH_METHODTYPE_UNKNOWN:0, TEXTPATH_METHODTYPE_ALIGN:1, TEXTPATH_METHODTYPE_STRETCH:2, TEXTPATH_SPACINGTYPE_UNKNOWN:0, TEXTPATH_SPACINGTYPE_AUTO:1, TEXTPATH_SPACINGTYPE_EXACT:2, TEXTPATH_SIDETYPE_UNKNOWN:0, TEXTPATH_SIDETYPE_LEFT:1, TEXTPATH_SIDETYPE_RIGHT:2 });\n"
        "  G._defAnimLen(SVGTextPathElement.prototype,'startOffset','startOffset','0',false,'x');\n"
        "  G._defAnimEnum(SVGTextPathElement.prototype,'method','method',{ align:1, stretch:2 }, 1);\n"
        "  G._defAnimEnum(SVGTextPathElement.prototype,'spacing','spacing',{ auto:1, exact:2 }, 2);\n"
        "  G._defAnimEnum(SVGTextPathElement.prototype,'side','side',{ left:1, right:2 }, 1);\n"
        "  G._defAnimHref(SVGTextPathElement.prototype);\n"
        "  class SVGSVGElement extends SVGGraphicsElement {\n"
        "    createSVGNumber(){ return new SVGNumber(0); }\n"
        "    createSVGLength(){ return new SVGLength(); }\n"
        "    createSVGAngle(){ return new SVGAngle(); }\n"
        "    createSVGPoint(){ return new SVGPoint(0, 0); }\n"
        "    createSVGMatrix(){ return new DOMMatrix(); }\n"
        "    createSVGRect(){ return new SVGRect(0, 0, 0, 0); }\n"
        "    createSVGTransform(){ return new SVGTransform(); }\n"
        "    createSVGTransformFromMatrix(m){ const t = new SVGTransform(); t.setMatrix(m); return t; }\n"
        "    getElementById(id){ const el = this.querySelector ? this.querySelector('#' + CSS.escape(String(id))) : null; return el ? (G._upgradeSvgNode ? G._upgradeSvgNode(el) : el) : null; }\n"
        "    setCurrentTime(sec){ const t = Number(sec); if (Number.isFinite(t)) this.setAttribute('data-gravity-smil-time', String(Math.max(0, t))); }\n"
        "    getCurrentTime(){ const v = parseFloat(this.getAttribute('data-gravity-smil-time') || '0'); return Number.isFinite(v) ? v : 0; }\n"
        "    pauseAnimations(){ this._gravitySmilPaused = true; }\n"
        "    unpauseAnimations(){ this._gravitySmilPaused = false; }\n"
        "    animationsPaused(){ return !!this._gravitySmilPaused; }\n"
        "    suspendRedraw(){ return 1; } unsuspendRedraw(){} unsuspendRedrawAll(){} forceRedraw(){}\n"
        "    deselectAll(){ try { const sel = globalThis.getSelection && globalThis.getSelection(); if (sel && sel.removeAllRanges) sel.removeAllRanges(); } catch(_){} }\n"
        "    _isOutermostSvg(){ return this.ownerSVGElement === null; }\n"
        "    get currentScale(){ if (!this._isOutermostSvg()) return 1; const v = Number(this._gravityCurrentScale); return Number.isFinite(v) && v > 0 ? v : 1; }\n"
        "    set currentScale(v){ if (!this._isOutermostSvg()) return; const n = Number(v); if (Number.isFinite(n)) { this._gravityCurrentScale = n; if (this === document.documentElement && n > 0 && this.style) { this.style.transformOrigin = '0 0'; this.style.transform = 'scale(' + n + ')'; } } }\n"
        "    get currentTranslate(){\n"
        "      return G._cached(this, 'CT', () => {\n"
        "        const el = this;\n"
        "        const pt = new SVGPoint(0, 0);\n"
        "        Object.defineProperties(pt, {\n"
        "          x: { get(){ return pt._x; }, set(v){ if (!el._isOutermostSvg()) throw new DOMException('NoModificationAllowedError','NoModificationAllowedError'); const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite'); pt._x = n; }, enumerable:true, configurable:true },\n"
        "          y: { get(){ return pt._y; }, set(v){ if (!el._isOutermostSvg()) throw new DOMException('NoModificationAllowedError','NoModificationAllowedError'); const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite'); pt._y = n; }, enumerable:true, configurable:true }\n"
        "        });\n"
        "        return pt;\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  G._defAnimLen(SVGSVGElement.prototype,'x','x','0',false,'x'); G._defAnimLen(SVGSVGElement.prototype,'y','y','0',false,'y');\n"
        "  G._defAnimLen(SVGSVGElement.prototype,'width','width','100%',true,'x'); G._defAnimLen(SVGSVGElement.prototype,'height','height','100%',true,'y');\n"
        "  G._defFitToViewBox(SVGSVGElement.prototype);\n"
        "  class SVGAElement extends SVGGraphicsElement {}\n"
        "  G._defAnimHref(SVGAElement.prototype); G._defAnimStr(SVGAElement.prototype,'target','target'); G._defRefPolicy(SVGAElement.prototype);\n"
        "  const _parseSvgAnchorUrl = (el) => {\n"
        "    const raw = G._readSvgHref(el);\n"
        "    if (!raw && !(el.hasAttributeNS ? (el.hasAttributeNS(null,'href') || el.hasAttributeNS(XLINK_NS,'href')) : el.hasAttribute('href'))) return null;\n"
        "    try { return new URL(raw, G._resolveSvgBase(el)); } catch(_) { return null; }\n"
        "  };\n"
        "  for (const part of ['origin','protocol','username','password','host','hostname','port','pathname','search','hash']) {\n"
        "    Object.defineProperty(SVGAElement.prototype, part, {\n"
        "      get(){ const u = _parseSvgAnchorUrl(this); if (!u) return part === 'protocol' ? ':' : ''; return u[part]; },\n"
        "      set(v){ if (part === 'origin') return; const u = _parseSvgAnchorUrl(this); if (!u) return; try { u[part] = String(v); G._writeSvgHref(this, u.href); } catch(_){} },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "  }\n"
        "  Object.assign(globalThis, { SVGGraphicsElement, SVGGeometryElement, SVGPathElement, SVGRectElement, SVGCircleElement, SVGEllipseElement,\n"
        "    SVGLineElement, SVGPolylineElement, SVGPolygonElement, SVGTextContentElement, SVGTextPositioningElement, SVGTextElement, SVGTSpanElement,\n"
        "    SVGTextPathElement, SVGSVGElement, SVGAElement });\n"
        "})();\n";
    std::string cls2_src;
    cls2_src.reserve(kSvgClassesPart2a.size() + kSvgClassesPart2b.size());
    cls2_src.append(kSvgClassesPart2a);
    cls2_src.append(kSvgClassesPart2b);
    eval_boot_script(vm, cls2_src, "<gravity-svg-classes-2>");

    static constexpr std::string_view kSvgClassesPart3a =
        "(function(){\n"
        "  const G = globalThis.__gSvg, SVG_NS = G.SVG_NS, _setConst = G._setConst;\n"
        "  const SE = globalThis.SVGElement, SGE = globalThis.SVGGraphicsElement;\n"
        "  const UNIT_MAP = { userSpaceOnUse: 1, objectBoundingBox: 2 };\n"
        "  class SVGGElement extends SGE {}\n"
        "  class SVGDefsElement extends SGE {}\n"
        "  class SVGSwitchElement extends SGE {}\n"
        "  class SVGSymbolElement extends SGE {} G._defFitToViewBox(SVGSymbolElement.prototype);\n"
        "  class SVGForeignObjectElement extends SGE {}\n"
        "  G._defAnimLen(SVGForeignObjectElement.prototype,'x','x','0',false,'x'); G._defAnimLen(SVGForeignObjectElement.prototype,'y','y','0',false,'y');\n"
        "  G._defAnimLen(SVGForeignObjectElement.prototype,'width','width','0',true,'x'); G._defAnimLen(SVGForeignObjectElement.prototype,'height','height','0',true,'y');\n"
        "  class SVGImageElement extends SGE {}\n"
        "  G._defAnimLen(SVGImageElement.prototype,'x','x','0',false,'x'); G._defAnimLen(SVGImageElement.prototype,'y','y','0',false,'y');\n"
        "  G._defAnimLen(SVGImageElement.prototype,'width','width','0',true,'x'); G._defAnimLen(SVGImageElement.prototype,'height','height','0',true,'y');\n"
        "  G._defAnimHref(SVGImageElement.prototype); G._defRefPolicy(SVGImageElement.prototype);\n"
        "  Object.defineProperty(SVGImageElement.prototype, 'fetchPriority', {\n"
        "    get(){ const v = String((this.getAttribute && this.getAttribute('fetchpriority')) || '').toLowerCase(); return (v === 'high' || v === 'low') ? v : 'auto'; },\n"
        "    set(v){ this.setAttribute('fetchpriority', String(v)); }, enumerable:true, configurable:true\n"
        "  });\n"
        "  Object.defineProperty(SVGImageElement.prototype, 'crossOrigin', {\n"
        "    get(){ if (!this.hasAttribute('crossorigin')) return null; const v = String(this.getAttribute('crossorigin')||'').toLowerCase(); return v === 'use-credentials' ? 'use-credentials' : 'anonymous'; },\n"
        "    set(v){ if (v === null) this.removeAttribute('crossorigin'); else this.setAttribute('crossorigin', String(v)); }, enumerable:true, configurable:true\n"
        "  });\n"
        "  Object.defineProperty(SVGImageElement.prototype, 'preserveAspectRatio', { get(){ return G._cached(this, 'PAR', () => new SVGAnimatedPreserveAspectRatio(new SVGPreserveAspectRatio(this, false), new SVGPreserveAspectRatio(this, true))); }, enumerable:true, configurable:true });\n"
        "  class SVGUseElement extends SGE {}\n"
        "  G._defAnimLen(SVGUseElement.prototype,'x','x','0',false,'x'); G._defAnimLen(SVGUseElement.prototype,'y','y','0',false,'y');\n"
        "  G._defAnimLen(SVGUseElement.prototype,'width','width','0',true,'x'); G._defAnimLen(SVGUseElement.prototype,'height','height','0',true,'y');\n"
        "  G._defAnimHref(SVGUseElement.prototype);\n"
        "  class SVGDescElement extends SE {} class SVGTitleElement extends SE {} class SVGMetadataElement extends SE {}\n"
        "  class SVGStyleElement extends SE {}\n"
        "  for (const attr of ['type','media','title']) {\n"
        "    Object.defineProperty(SVGStyleElement.prototype, attr, { get(){ return this.getAttribute(attr) || ''; }, set(v){ this.setAttribute(attr, String(v)); }, enumerable:true, configurable:true });\n"
        "  }\n"
        "  class SVGScriptElement extends SE {} G._defAnimHref(SVGScriptElement.prototype); G._defRefPolicy(SVGScriptElement.prototype);\n"
        "  Object.defineProperty(SVGScriptElement.prototype, 'type', { get(){ return this.getAttribute('type') || ''; }, set(v){ this.setAttribute('type', String(v)); }, enumerable:true, configurable:true });\n"
        "  Object.defineProperty(SVGScriptElement.prototype, 'crossOrigin', {\n"
        "    get(){ if (!this.hasAttribute('crossorigin')) return null; const v = String(this.getAttribute('crossorigin')||'').toLowerCase(); return v === 'use-credentials' ? 'use-credentials' : 'anonymous'; },\n"
        "    set(v){ if (v === null) this.removeAttribute('crossorigin'); else this.setAttribute('crossorigin', String(v)); }, enumerable:true, configurable:true\n"
        "  });\n"
        "  Object.defineProperty(SVGScriptElement.prototype, 'async', {\n"
        "    get(){ return this._forceAsync !== undefined ? this._forceAsync : this.hasAttribute('async'); },\n"
        "    set(v){ this._forceAsync = !!v; if (v) this.setAttribute('async', ''); else this.removeAttribute('async'); }, enumerable:true, configurable:true\n"
        "  });\n"
        "  class SVGViewElement extends SE {} G._defFitToViewBox(SVGViewElement.prototype);\n"
        "  class SVGAnimationElement extends SE {\n"
        "    beginElement(){ const svg = this.ownerSVGElement || (this.closest && this.closest('svg')) || document.documentElement; const cur = (svg && svg.getCurrentTime) ? svg.getCurrentTime() : 0; this.setAttribute('begin', cur + 's'); }\n"
        "    beginElementAt(off){ const svg = this.ownerSVGElement || (this.closest && this.closest('svg')) || document.documentElement; const cur = (svg && svg.getCurrentTime) ? svg.getCurrentTime() : 0; this.setAttribute('begin', (cur + (Number(off)||0)) + 's'); }\n"
        "    endElement(){ this.setAttribute('end', '0s'); } endElementAt(off){ this.setAttribute('end', (Number(off)||0) + 's'); }\n"
        "    getStartTime(){ return parseFloat(this.getAttribute('begin') || '0') || 0; }\n"
        "    getCurrentTime(){ const svg = this.ownerSVGElement; return svg && svg.getCurrentTime ? svg.getCurrentTime() : 0; }\n"
        "    getSimpleDuration(){ const d = parseFloat(this.getAttribute('dur') || '0'); if (!(d > 0)) throw new DOMException('NotSupportedError','NotSupportedError'); return d; }\n"
        "  }\n"
        "  G._defAnimHref(SVGAnimationElement.prototype);\n"
        "  class SVGAnimateElement extends SVGAnimationElement {} class SVGSetElement extends SVGAnimationElement {}\n"
        "  class SVGAnimateMotionElement extends SVGAnimationElement {} class SVGAnimateTransformElement extends SVGAnimationElement {}\n"
        "  class SVGMPathElement extends SE {} G._defAnimHref(SVGMPathElement.prototype);\n"
        "  /* NOTE: Per svg/historical.html, ClipPath/Filter/Gradient/Mask/Pattern MUST NOT expose SVG_UNIT_TYPE_* constants! */\n"
        "  class SVGClipPathElement extends SE {}\n"
        "  G._defAnimEnum(SVGClipPathElement.prototype,'clipPathUnits','clipPathUnits',UNIT_MAP, 1);\n"
        "  G._defAnimXfList(SVGClipPathElement.prototype,'transform','transform');\n"
        "  class SVGMaskElement extends SE {}\n"
        "  G._defAnimEnum(SVGMaskElement.prototype,'maskUnits','maskUnits',UNIT_MAP, 2);\n"
        "  G._defAnimEnum(SVGMaskElement.prototype,'maskContentUnits','maskContentUnits',UNIT_MAP, 1);\n"
        "  G._defAnimLen(SVGMaskElement.prototype,'x','x','-10%',false,'x'); G._defAnimLen(SVGMaskElement.prototype,'y','y','-10%',false,'y');\n"
        "  G._defAnimLen(SVGMaskElement.prototype,'width','width','120%',true,'x'); G._defAnimLen(SVGMaskElement.prototype,'height','height','120%',true,'y');\n"
        "  class SVGMarkerElement extends SE {\n"
        "    setOrientToAuto(){ this.setAttribute('orient', 'auto'); }\n"
        "    setOrientToAngle(a){ this.setAttribute('orient', a && a.valueAsString ? a.valueAsString : '0'); }\n"
        "  }\n"
        "  _setConst(SVGMarkerElement, { SVG_MARKERUNITS_UNKNOWN:0, SVG_MARKERUNITS_USERSPACEONUSE:1, SVG_MARKERUNITS_STROKEWIDTH:2, SVG_MARKER_ORIENT_UNKNOWN:0, SVG_MARKER_ORIENT_AUTO:1, SVG_MARKER_ORIENT_ANGLE:2, SVG_MARKER_ORIENT_AUTO_START_REVERSE:3 });\n"
        "  G._defAnimLen(SVGMarkerElement.prototype,'refX','refX','0',false,'x'); G._defAnimLen(SVGMarkerElement.prototype,'refY','refY','0',false,'y');\n"
        "  G._defAnimLen(SVGMarkerElement.prototype,'markerWidth','markerWidth','3',true,'x'); G._defAnimLen(SVGMarkerElement.prototype,'markerHeight','markerHeight','3',true,'y');\n"
        "  G._defAnimEnum(SVGMarkerElement.prototype,'markerUnits','markerUnits',{ userSpaceOnUse:1, strokeWidth:2 }, 2);\n"
        "  Object.defineProperty(SVGMarkerElement.prototype, 'orientType', { get(){\n"
        "    return G._cached(this, 'E:orientType', () => new SVGAnimatedEnumeration(\n"
        "      () => { const raw = (this.getAttribute('orient')||'').trim(); if (raw === 'auto') return 1; if (raw === 'auto-start-reverse') return 3; return 2; },\n"
        "      v => { if (v === 1) this.setAttribute('orient','auto'); else if (v === 2) this.setAttribute('orient','0'); else if (v === 3) this.setAttribute('orient','auto-start-reverse'); else throw new TypeError('Invalid orient'); }\n"
        "    ));\n"
        "  }, enumerable:true, configurable:true });\n"
        "  Object.defineProperty(SVGMarkerElement.prototype, 'orientAngle', { get(){\n"
        "    return G._cached(this, 'A:orient', () => new SVGAnimatedAngle(new SVGAngle({ el:this, attr:'orient', readOnly:false }), new SVGAngle({ el:this, attr:'orient', readOnly:true })));\n"
        "  }, enumerable:true, configurable:true });\n"
        "  G._defFitToViewBox(SVGMarkerElement.prototype);\n"
        "  class SVGPatternElement extends SE {}\n"
        "  G._defAnimEnum(SVGPatternElement.prototype,'patternUnits','patternUnits',UNIT_MAP, 2);\n"
        "  G._defAnimEnum(SVGPatternElement.prototype,'patternContentUnits','patternContentUnits',UNIT_MAP, 1);\n"
        "  G._defAnimXfList(SVGPatternElement.prototype,'patternTransform','patternTransform');\n"
        "  G._defAnimLen(SVGPatternElement.prototype,'x','x','0',false,'x'); G._defAnimLen(SVGPatternElement.prototype,'y','y','0',false,'y');\n"
        "  G._defAnimLen(SVGPatternElement.prototype,'width','width','0',true,'x'); G._defAnimLen(SVGPatternElement.prototype,'height','height','0',true,'y');\n"
        "  G._defFitToViewBox(SVGPatternElement.prototype); G._defAnimHref(SVGPatternElement.prototype);\n"
        "  class SVGGradientElement extends SE {}\n"
        "  _setConst(SVGGradientElement, { SVG_SPREADMETHOD_UNKNOWN:0, SVG_SPREADMETHOD_PAD:1, SVG_SPREADMETHOD_REFLECT:2, SVG_SPREADMETHOD_REPEAT:3 });\n"
        "  G._defAnimEnum(SVGGradientElement.prototype,'gradientUnits','gradientUnits',UNIT_MAP, 2);\n"
        "  G._defAnimXfList(SVGGradientElement.prototype,'gradientTransform','gradientTransform');\n"
        "  G._defAnimEnum(SVGGradientElement.prototype,'spreadMethod','spreadMethod',{ pad:1, reflect:2, repeat:3 }, 1);\n"
        "  G._defAnimHref(SVGGradientElement.prototype);\n"
        "  class SVGLinearGradientElement extends SVGGradientElement {}\n"
        "  G._defAnimLen(SVGLinearGradientElement.prototype,'x1','x1','0%',false,'x'); G._defAnimLen(SVGLinearGradientElement.prototype,'y1','y1','0%',false,'y');\n"
        "  G._defAnimLen(SVGLinearGradientElement.prototype,'x2','x2','100%',false,'x'); G._defAnimLen(SVGLinearGradientElement.prototype,'y2','y2','0%',false,'y');\n"
        "  class SVGRadialGradientElement extends SVGGradientElement {}\n"
        "  G._defAnimLen(SVGRadialGradientElement.prototype,'cx','cx','50%',false,'x'); G._defAnimLen(SVGRadialGradientElement.prototype,'cy','cy','50%',false,'y');\n"
        "  G._defAnimLen(SVGRadialGradientElement.prototype,'r','r','50%',true,'xy'); G._defAnimLen(SVGRadialGradientElement.prototype,'fx','fx','50%',false,'x');\n"
        "  G._defAnimLen(SVGRadialGradientElement.prototype,'fy','fy','50%',false,'y'); G._defAnimLen(SVGRadialGradientElement.prototype,'fr','fr','0%',true,'xy');\n"
        "  class SVGStopElement extends SE {} G._defAnimNum(SVGStopElement.prototype,'offset','offset',0,true);\n"
        "  class SVGFilterElement extends SE {}\n"
        "  G._defAnimEnum(SVGFilterElement.prototype,'filterUnits','filterUnits',UNIT_MAP, 2);\n"
        "  G._defAnimEnum(SVGFilterElement.prototype,'primitiveUnits','primitiveUnits',UNIT_MAP, 1);\n"
        "  G._defAnimLen(SVGFilterElement.prototype,'x','x','-10%',false,'x'); G._defAnimLen(SVGFilterElement.prototype,'y','y','-10%',false,'y');\n"
        "  G._defAnimLen(SVGFilterElement.prototype,'width','width','120%',true,'x'); G._defAnimLen(SVGFilterElement.prototype,'height','height','120%',true,'y');\n";
    static constexpr std::string_view kSvgClassesPart3b =
        "  /* Filter Effects 1 primitive elements */\n"
        "  const BLEND_MODES = { normal:1, multiply:2, screen:3, darken:4, lighten:5, overlay:6, 'color-dodge':7, 'color-burn':8, 'hard-light':9, 'soft-light':10, difference:11, exclusion:12, hue:13, saturation:14, color:15, luminosity:16 };\n"
        "  class SVGFEBlendElement extends SE {} G._defFilterStd(SVGFEBlendElement.prototype); G._defAnimStr(SVGFEBlendElement.prototype,'in1','in'); G._defAnimStr(SVGFEBlendElement.prototype,'in2','in2'); G._defAnimEnum(SVGFEBlendElement.prototype,'mode','mode',BLEND_MODES,1);\n"
        "  _setConst(SVGFEBlendElement, { SVG_FEBLEND_MODE_UNKNOWN:0, SVG_FEBLEND_MODE_NORMAL:1, SVG_FEBLEND_MODE_MULTIPLY:2, SVG_FEBLEND_MODE_SCREEN:3, SVG_FEBLEND_MODE_DARKEN:4, SVG_FEBLEND_MODE_LIGHTEN:5, SVG_FEBLEND_MODE_OVERLAY:6, SVG_FEBLEND_MODE_COLOR_DODGE:7, SVG_FEBLEND_MODE_COLOR_BURN:8, SVG_FEBLEND_MODE_HARD_LIGHT:9, SVG_FEBLEND_MODE_SOFT_LIGHT:10, SVG_FEBLEND_MODE_DIFFERENCE:11, SVG_FEBLEND_MODE_EXCLUSION:12, SVG_FEBLEND_MODE_HUE:13, SVG_FEBLEND_MODE_SATURATION:14, SVG_FEBLEND_MODE_COLOR:15, SVG_FEBLEND_MODE_LUMINOSITY:16 });\n"
        "  class SVGFEColorMatrixElement extends SE {} G._defFilterStd(SVGFEColorMatrixElement.prototype); G._defAnimStr(SVGFEColorMatrixElement.prototype,'in1','in'); G._defAnimEnum(SVGFEColorMatrixElement.prototype,'type','type',{ matrix:1, saturate:2, hueRotate:3, luminanceToAlpha:4 },1); G._defAnimNumList(SVGFEColorMatrixElement.prototype,'values','values');\n"
        "  _setConst(SVGFEColorMatrixElement, { SVG_FECOLORMATRIX_TYPE_UNKNOWN:0, SVG_FECOLORMATRIX_TYPE_MATRIX:1, SVG_FECOLORMATRIX_TYPE_SATURATE:2, SVG_FECOLORMATRIX_TYPE_HUEROTATE:3, SVG_FECOLORMATRIX_TYPE_LUMINANCETOALPHA:4 });\n"
        "  class SVGFEComponentTransferElement extends SE {} G._defFilterStd(SVGFEComponentTransferElement.prototype); G._defAnimStr(SVGFEComponentTransferElement.prototype,'in1','in');\n"
        "  class SVGComponentTransferFunctionElement extends SE {}\n"
        "  _setConst(SVGComponentTransferFunctionElement, { SVG_FECOMPONENTTRANSFER_TYPE_UNKNOWN:0, SVG_FECOMPONENTTRANSFER_TYPE_IDENTITY:1, SVG_FECOMPONENTTRANSFER_TYPE_TABLE:2, SVG_FECOMPONENTTRANSFER_TYPE_DISCRETE:3, SVG_FECOMPONENTTRANSFER_TYPE_LINEAR:4, SVG_FECOMPONENTTRANSFER_TYPE_GAMMA:5 });\n"
        "  G._defAnimEnum(SVGComponentTransferFunctionElement.prototype,'type','type',{ identity:1, table:2, discrete:3, linear:4, gamma:5 },1);\n"
        "  G._defAnimNumList(SVGComponentTransferFunctionElement.prototype,'tableValues','tableValues');\n"
        "  G._defAnimNum(SVGComponentTransferFunctionElement.prototype,'slope','slope',1); G._defAnimNum(SVGComponentTransferFunctionElement.prototype,'intercept','intercept',0);\n"
        "  G._defAnimNum(SVGComponentTransferFunctionElement.prototype,'amplitude','amplitude',1); G._defAnimNum(SVGComponentTransferFunctionElement.prototype,'exponent','exponent',1);\n"
        "  G._defAnimNum(SVGComponentTransferFunctionElement.prototype,'offset','offset',0);\n"
        "  class SVGFEFuncRElement extends SVGComponentTransferFunctionElement {} class SVGFEFuncGElement extends SVGComponentTransferFunctionElement {}\n"
        "  class SVGFEFuncBElement extends SVGComponentTransferFunctionElement {} class SVGFEFuncAElement extends SVGComponentTransferFunctionElement {}\n"
        "  class SVGFECompositeElement extends SE {} G._defFilterStd(SVGFECompositeElement.prototype); G._defAnimStr(SVGFECompositeElement.prototype,'in1','in'); G._defAnimStr(SVGFECompositeElement.prototype,'in2','in2');\n"
        "  _setConst(SVGFECompositeElement, { SVG_FECOMPOSITE_OPERATOR_UNKNOWN:0, SVG_FECOMPOSITE_OPERATOR_OVER:1, SVG_FECOMPOSITE_OPERATOR_IN:2, SVG_FECOMPOSITE_OPERATOR_OUT:3, SVG_FECOMPOSITE_OPERATOR_ATOP:4, SVG_FECOMPOSITE_OPERATOR_XOR:5, SVG_FECOMPOSITE_OPERATOR_ARITHMETIC:6, SVG_FECOMPOSITE_OPERATOR_LIGHTER:7 });\n"
        "  G._defAnimEnum(SVGFECompositeElement.prototype,'operator','operator',{ over:1, in:2, out:3, atop:4, xor:5, arithmetic:6, lighter:7 },1);\n"
        "  G._defAnimNum(SVGFECompositeElement.prototype,'k1','k1',0); G._defAnimNum(SVGFECompositeElement.prototype,'k2','k2',0); G._defAnimNum(SVGFECompositeElement.prototype,'k3','k3',0); G._defAnimNum(SVGFECompositeElement.prototype,'k4','k4',0);\n"
        "  class SVGFEConvolveMatrixElement extends SE {} G._defFilterStd(SVGFEConvolveMatrixElement.prototype); G._defAnimStr(SVGFEConvolveMatrixElement.prototype,'in1','in');\n"
        "  _setConst(SVGFEConvolveMatrixElement, { SVG_EDGEMODE_UNKNOWN:0, SVG_EDGEMODE_DUPLICATE:1, SVG_EDGEMODE_WRAP:2, SVG_EDGEMODE_NONE:3 });\n"
        "  G._defAnimEnum(SVGFEConvolveMatrixElement.prototype,'edgeMode','edgeMode',{ duplicate:1, wrap:2, none:3 },1);\n"
        "  G._defAnimIntPair(SVGFEConvolveMatrixElement.prototype,'orderX','orderY','order',3,3);\n"
        "  G._defAnimNum(SVGFEConvolveMatrixElement.prototype,'divisor','divisor',1); G._defAnimNum(SVGFEConvolveMatrixElement.prototype,'bias','bias',0);\n"
        "  G._defAnimNumPair(SVGFEConvolveMatrixElement.prototype,'kernelUnitLengthX','kernelUnitLengthY','kernelUnitLength',0,0);\n"
        "  G._defAnimNumList(SVGFEConvolveMatrixElement.prototype,'kernelMatrix','kernelMatrix'); G._defAnimInt(SVGFEConvolveMatrixElement.prototype,'targetX','targetX',0); G._defAnimInt(SVGFEConvolveMatrixElement.prototype,'targetY','targetY',0); G._defAnimBool(SVGFEConvolveMatrixElement.prototype,'preserveAlpha','preserveAlpha',false);\n"
        "  class SVGFEDiffuseLightingElement extends SE {} G._defFilterStd(SVGFEDiffuseLightingElement.prototype); G._defAnimStr(SVGFEDiffuseLightingElement.prototype,'in1','in');\n"
        "  G._defAnimNum(SVGFEDiffuseLightingElement.prototype,'surfaceScale','surfaceScale',1); G._defAnimNum(SVGFEDiffuseLightingElement.prototype,'diffuseConstant','diffuseConstant',1); G._defAnimNumPair(SVGFEDiffuseLightingElement.prototype,'kernelUnitLengthX','kernelUnitLengthY','kernelUnitLength',0,0);\n"
        "  class SVGFEDisplacementMapElement extends SE {} G._defFilterStd(SVGFEDisplacementMapElement.prototype); G._defAnimStr(SVGFEDisplacementMapElement.prototype,'in1','in'); G._defAnimStr(SVGFEDisplacementMapElement.prototype,'in2','in2'); G._defAnimNum(SVGFEDisplacementMapElement.prototype,'scale','scale',0);\n"
        "  _setConst(SVGFEDisplacementMapElement, { SVG_CHANNEL_UNKNOWN:0, SVG_CHANNEL_R:1, SVG_CHANNEL_G:2, SVG_CHANNEL_B:3, SVG_CHANNEL_A:4 });\n"
        "  G._defAnimEnum(SVGFEDisplacementMapElement.prototype,'xChannelSelector','xChannelSelector',{ R:1, G:2, B:3, A:4 },4); G._defAnimEnum(SVGFEDisplacementMapElement.prototype,'yChannelSelector','yChannelSelector',{ R:1, G:2, B:3, A:4 },4);\n"
        "  class SVGFEDistantLightElement extends SE {} G._defAnimNum(SVGFEDistantLightElement.prototype,'azimuth','azimuth',0); G._defAnimNum(SVGFEDistantLightElement.prototype,'elevation','elevation',0);\n"
        "  class SVGFEDropShadowElement extends SE { setStdDeviation(x,y){ this.setAttribute('stdDeviation', G._fmtN(x)+' '+G._fmtN(y)); } } G._defFilterStd(SVGFEDropShadowElement.prototype); G._defAnimStr(SVGFEDropShadowElement.prototype,'in1','in'); G._defAnimNum(SVGFEDropShadowElement.prototype,'dx','dx',2); G._defAnimNum(SVGFEDropShadowElement.prototype,'dy','dy',2); G._defAnimNumPair(SVGFEDropShadowElement.prototype,'stdDeviationX','stdDeviationY','stdDeviation',2,2);\n"
        "  class SVGFEFloodElement extends SE {} G._defFilterStd(SVGFEFloodElement.prototype);\n"
        "  class SVGFEGaussianBlurElement extends SE { setStdDeviation(x,y){ this.setAttribute('stdDeviation', G._fmtN(x)+' '+G._fmtN(y)); } } G._defFilterStd(SVGFEGaussianBlurElement.prototype); G._defAnimStr(SVGFEGaussianBlurElement.prototype,'in1','in'); G._defAnimNumPair(SVGFEGaussianBlurElement.prototype,'stdDeviationX','stdDeviationY','stdDeviation',0,0);\n"
        "  _setConst(SVGFEGaussianBlurElement, { SVG_EDGEMODE_UNKNOWN:0, SVG_EDGEMODE_DUPLICATE:1, SVG_EDGEMODE_WRAP:2, SVG_EDGEMODE_NONE:3 });\n"
        "  G._defAnimEnum(SVGFEGaussianBlurElement.prototype,'edgeMode','edgeMode',{ duplicate:1, wrap:2, none:3 },3);\n"
        "  class SVGFEImageElement extends SE {} G._defFilterStd(SVGFEImageElement.prototype); G._defAnimHref(SVGFEImageElement.prototype);\n"
        "  class SVGFEMergeElement extends SE {} G._defFilterStd(SVGFEMergeElement.prototype);\n"
        "  class SVGFEMergeNodeElement extends SE {} G._defAnimStr(SVGFEMergeNodeElement.prototype,'in1','in');\n"
        "  class SVGFEMorphologyElement extends SE {} G._defFilterStd(SVGFEMorphologyElement.prototype); G._defAnimStr(SVGFEMorphologyElement.prototype,'in1','in'); G._defAnimNumPair(SVGFEMorphologyElement.prototype,'radiusX','radiusY','radius',0,0);\n"
        "  _setConst(SVGFEMorphologyElement, { SVG_MORPHOLOGY_OPERATOR_UNKNOWN:0, SVG_MORPHOLOGY_OPERATOR_ERODE:1, SVG_MORPHOLOGY_OPERATOR_DILATE:2 });\n"
        "  G._defAnimEnum(SVGFEMorphologyElement.prototype,'operator','operator',{ erode:1, dilate:2 },1);\n"
        "  class SVGFEOffsetElement extends SE {} G._defFilterStd(SVGFEOffsetElement.prototype); G._defAnimStr(SVGFEOffsetElement.prototype,'in1','in'); G._defAnimNum(SVGFEOffsetElement.prototype,'dx','dx',0); G._defAnimNum(SVGFEOffsetElement.prototype,'dy','dy',0);\n"
        "  class SVGFEPointLightElement extends SE {} G._defAnimNum(SVGFEPointLightElement.prototype,'x','x',0); G._defAnimNum(SVGFEPointLightElement.prototype,'y','y',0); G._defAnimNum(SVGFEPointLightElement.prototype,'z','z',0);\n"
        "  class SVGFESpecularLightingElement extends SE {} G._defFilterStd(SVGFESpecularLightingElement.prototype); G._defAnimStr(SVGFESpecularLightingElement.prototype,'in1','in');\n"
        "  G._defAnimNum(SVGFESpecularLightingElement.prototype,'surfaceScale','surfaceScale',1); G._defAnimNum(SVGFESpecularLightingElement.prototype,'specularConstant','specularConstant',1); G._defAnimNum(SVGFESpecularLightingElement.prototype,'specularExponent','specularExponent',1); G._defAnimNumPair(SVGFESpecularLightingElement.prototype,'kernelUnitLengthX','kernelUnitLengthY','kernelUnitLength',0,0);\n"
        "  class SVGFESpotLightElement extends SE {} G._defAnimNum(SVGFESpotLightElement.prototype,'x','x',0); G._defAnimNum(SVGFESpotLightElement.prototype,'y','y',0); G._defAnimNum(SVGFESpotLightElement.prototype,'z','z',0); G._defAnimNum(SVGFESpotLightElement.prototype,'pointsAtX','pointsAtX',0); G._defAnimNum(SVGFESpotLightElement.prototype,'pointsAtY','pointsAtY',0); G._defAnimNum(SVGFESpotLightElement.prototype,'pointsAtZ','pointsAtZ',0); G._defAnimNum(SVGFESpotLightElement.prototype,'specularExponent','specularExponent',1); G._defAnimNum(SVGFESpotLightElement.prototype,'limitingConeAngle','limitingConeAngle',0);\n"
        "  class SVGFETileElement extends SE {} G._defFilterStd(SVGFETileElement.prototype); G._defAnimStr(SVGFETileElement.prototype,'in1','in');\n"
        "  class SVGFETurbulenceElement extends SE {} G._defFilterStd(SVGFETurbulenceElement.prototype); G._defAnimNumPair(SVGFETurbulenceElement.prototype,'baseFrequencyX','baseFrequencyY','baseFrequency',0,0); G._defAnimInt(SVGFETurbulenceElement.prototype,'numOctaves','numOctaves',1); G._defAnimNum(SVGFETurbulenceElement.prototype,'seed','seed',0);\n"
        "  _setConst(SVGFETurbulenceElement, { SVG_TURBULENCE_TYPE_UNKNOWN:0, SVG_TURBULENCE_TYPE_FRACTALNOISE:1, SVG_TURBULENCE_TYPE_TURBULENCE:2, SVG_STITCHTYPE_UNKNOWN:0, SVG_STITCHTYPE_STITCH:1, SVG_STITCHTYPE_NOSTITCH:2 });\n"
        "  G._defAnimEnum(SVGFETurbulenceElement.prototype,'type','type',{ fractalNoise:1, turbulence:2 },2); G._defAnimEnum(SVGFETurbulenceElement.prototype,'stitchTiles','stitchTiles',{ stitch:1, noStitch:2 },2);\n"
        "  Object.assign(globalThis, { SVGGElement, SVGDefsElement, SVGSwitchElement, SVGSymbolElement, SVGForeignObjectElement, SVGImageElement,\n"
        "    SVGUseElement, SVGDescElement, SVGTitleElement, SVGMetadataElement, SVGStyleElement, SVGScriptElement, SVGViewElement,\n"
        "    SVGAnimationElement, SVGAnimateElement, SVGSetElement, SVGAnimateMotionElement, SVGAnimateTransformElement, SVGMPathElement,\n"
        "    SVGClipPathElement, SVGMaskElement, SVGMarkerElement, SVGPatternElement, SVGGradientElement,\n"
        "    SVGLinearGradientElement, SVGRadialGradientElement, SVGStopElement, SVGFilterElement, SVGFEBlendElement, SVGFEColorMatrixElement,\n"
        "    SVGFEComponentTransferElement, SVGComponentTransferFunctionElement, SVGFEFuncRElement, SVGFEFuncGElement, SVGFEFuncBElement,\n"
        "    SVGFEFuncAElement, SVGFECompositeElement, SVGFEConvolveMatrixElement, SVGFEDiffuseLightingElement, SVGFEDisplacementMapElement,\n"
        "    SVGFEDistantLightElement, SVGFEDropShadowElement, SVGFEFloodElement, SVGFEGaussianBlurElement, SVGFEImageElement, SVGFEMergeElement,\n"
        "    SVGFEMergeNodeElement, SVGFEMorphologyElement, SVGFEOffsetElement, SVGFEPointLightElement, SVGFESpecularLightingElement,\n"
        "    SVGFESpotLightElement, SVGFETileElement, SVGFETurbulenceElement });\n"
        "  const TAG_PROTOS = Object.create(null);\n";
    static constexpr std::string_view kSvgClassesPart3c =
        "  const _regTag = (tag, ctor) => { if (ctor && ctor.prototype && ctor.name) { try { Object.defineProperty(ctor.prototype, Symbol.toStringTag, { value: ctor.name, configurable: true }); } catch(_) {} } TAG_PROTOS[tag] = ctor.prototype; TAG_PROTOS[tag.toLowerCase()] = ctor.prototype; };\n"
        "  _regTag('svg',SVGSVGElement); _regTag('g',SVGGElement); _regTag('defs',SVGDefsElement); _regTag('switch',SVGSwitchElement);\n"
        "  _regTag('symbol',SVGSymbolElement); _regTag('a',SVGAElement); _regTag('foreignObject',SVGForeignObjectElement);\n"
        "  _regTag('image',SVGImageElement); _regTag('use',SVGUseElement); _regTag('path',SVGPathElement); _regTag('rect',SVGRectElement);\n"
        "  _regTag('circle',SVGCircleElement); _regTag('ellipse',SVGEllipseElement); _regTag('line',SVGLineElement);\n"
        "  _regTag('polyline',SVGPolylineElement); _regTag('polygon',SVGPolygonElement); _regTag('text',SVGTextElement);\n"
        "  _regTag('tspan',SVGTSpanElement); _regTag('textPath',SVGTextPathElement); _regTag('desc',SVGDescElement);\n"
        "  _regTag('title',SVGTitleElement); _regTag('metadata',SVGMetadataElement); _regTag('style',SVGStyleElement);\n"
        "  _regTag('script',SVGScriptElement); _regTag('view',SVGViewElement); _regTag('animate',SVGAnimateElement);\n"
        "  _regTag('set',SVGSetElement); _regTag('animateMotion',SVGAnimateMotionElement); _regTag('animateTransform',SVGAnimateTransformElement);\n"
        "  _regTag('mpath',SVGMPathElement); _regTag('clipPath',SVGClipPathElement);\n"
        "  _regTag('mask',SVGMaskElement); _regTag('marker',SVGMarkerElement); _regTag('pattern',SVGPatternElement);\n"
        "  _regTag('linearGradient',SVGLinearGradientElement); _regTag('radialGradient',SVGRadialGradientElement);\n"
        "  _regTag('stop',SVGStopElement); _regTag('filter',SVGFilterElement); _regTag('feBlend',SVGFEBlendElement);\n"
        "  _regTag('feColorMatrix',SVGFEColorMatrixElement); _regTag('feComponentTransfer',SVGFEComponentTransferElement);\n"
        "  _regTag('feFuncR',SVGFEFuncRElement); _regTag('feFuncG',SVGFEFuncGElement); _regTag('feFuncB',SVGFEFuncBElement);\n"
        "  _regTag('feFuncA',SVGFEFuncAElement); _regTag('feComposite',SVGFECompositeElement); _regTag('feConvolveMatrix',SVGFEConvolveMatrixElement);\n"
        "  _regTag('feDiffuseLighting',SVGFEDiffuseLightingElement); _regTag('feDisplacementMap',SVGFEDisplacementMapElement);\n"
        "  _regTag('feDistantLight',SVGFEDistantLightElement); _regTag('feDropShadow',SVGFEDropShadowElement); _regTag('feFlood',SVGFEFloodElement);\n"
        "  _regTag('feGaussianBlur',SVGFEGaussianBlurElement); _regTag('feImage',SVGFEImageElement); _regTag('feMerge',SVGFEMergeElement);\n"
        "  _regTag('feMergeNode',SVGFEMergeNodeElement); _regTag('feMorphology',SVGFEMorphologyElement); _regTag('feOffset',SVGFEOffsetElement);\n"
        "  _regTag('fePointLight',SVGFEPointLightElement); _regTag('feSpecularLighting',SVGFESpecularLightingElement);\n"
        "  _regTag('feSpotLight',SVGFESpotLightElement); _regTag('feTile',SVGFETileElement); _regTag('feTurbulence',SVGFETurbulenceElement);\n"
        "  const _getProto = Object.getPrototypeOf, _setProto = Object.setPrototypeOf, _SEp = SE.prototype, _hasOwn = Object.prototype.hasOwnProperty;\n"
        "  const _upgradeSvgNode = (node) => {\n"
        "    if (node && typeof node === 'object' && _getProto(node) === _SEp) {\n"
        "      const p = TAG_PROTOS[node.localName];\n"
        "      if (p) _setProto(node, p);\n"
        "    }\n"
        "    return node;\n"
        "  };\n"
        "  const _upgradeList = (list) => {\n"
        "    if (list && typeof list.length === 'number') {\n"
        "      for (let i = 0, n = list.length; i < n; i++) {\n"
        "        const nd = list[i];\n"
        "        if (nd && typeof nd === 'object' && _getProto(nd) === _SEp) { const p = TAG_PROTOS[nd.localName]; if (p) _setProto(nd, p); }\n"
        "      }\n"
        "    }\n"
        "    return list;\n"
        "  };\n"
        "  G._upgradeSvgNode = _upgradeSvgNode;\n"
        "  const _wrapRet = (obj, key, isList) => {\n"
        "    if (!obj || typeof obj[key] !== 'function') return;\n"
        "    if (obj === globalThis.document && !_hasOwn.call(obj, key)) return;\n"
        "    const orig = obj[key];\n"
        "    const req1 = (key === 'querySelector' || key === 'querySelectorAll' || key === 'getElementById');\n"
        "    if (isList) {\n"
        "      obj[key] = function(){ if (req1 && arguments.length < 1) throw new TypeError('Failed to execute ' + key + ': 1 argument required, but only 0 present.'); const r = orig.apply(this, arguments); if (r && typeof r.length === 'number') { const fh = G._onQueryNode; for (let i = 0, n = r.length; i < n; i++) { const nd = r[i]; if (nd && typeof nd === 'object') { if (_getProto(nd) === _SEp) { const p = TAG_PROTOS[nd.localName]; if (p) _setProto(nd, p); } else if (fh) fh(nd); } } } return r; };\n"
        "    } else {\n"
        "      obj[key] = function(){ if (req1 && arguments.length < 1) throw new TypeError('Failed to execute ' + key + ': 1 argument required, but only 0 present.'); const r = orig.apply(this, arguments); if (r && typeof r === 'object') { if (_getProto(r) === _SEp) { const p = TAG_PROTOS[r.localName]; if (p) _setProto(r, p); } else if (G._onQueryNode) G._onQueryNode(r); } return r; };\n"
        "    }\n"
        "  };\n"
        "  for (const host of [globalThis.Document && globalThis.Document.prototype, globalThis.document]) {\n"
        "    _wrapRet(host, 'createElementNS', false); _wrapRet(host, 'getElementById', false);\n"
        "    _wrapRet(host, 'querySelector', false); _wrapRet(host, 'querySelectorAll', true);\n"
        "    _wrapRet(host, 'getElementsByTagName', true); _wrapRet(host, 'getElementsByTagNameNS', true);\n"
        "    _wrapRet(host, 'getElementsByClassName', true); _wrapRet(host, 'importNode', false); _wrapRet(host, 'adoptNode', false);\n"
        "  }\n"
        "  for (const host of [globalThis.Element && globalThis.Element.prototype, globalThis.DocumentFragment && globalThis.DocumentFragment.prototype]) {\n"
        "    _wrapRet(host, 'querySelector', false); _wrapRet(host, 'querySelectorAll', true);\n"
        "    _wrapRet(host, 'getElementsByTagName', true); _wrapRet(host, 'getElementsByTagNameNS', true);\n"
        "    _wrapRet(host, 'getElementsByClassName', true); _wrapRet(host, 'closest', false); _wrapRet(host, 'getElementById', false);\n"
        "  }\n"
        "  if (globalThis.Node && globalThis.Node.prototype) _wrapRet(globalThis.Node.prototype, 'cloneNode', false);\n"
        "  const _wrapGetter = (proto, prop, isList) => {\n"
        "    if (!proto) return;\n"
        "    const desc = Object.getOwnPropertyDescriptor(proto, prop);\n"
        "    if (desc && desc.get && desc.configurable) {\n"
        "      const og = desc.get;\n"
        "      if (isList) {\n"
        "        Object.defineProperty(proto, prop, { get(){ const r = og.call(this); if (r && typeof r.length === 'number') { for (let i = 0, n = r.length; i < n; i++) { const nd = r[i]; if (nd && typeof nd === 'object' && _getProto(nd) === _SEp) { const p = TAG_PROTOS[nd.localName]; if (p) _setProto(nd, p); } } } return r; }, set: desc.set, enumerable: desc.enumerable, configurable: true });\n"
        "      } else {\n"
        "        Object.defineProperty(proto, prop, { get(){ const r = og.call(this); if (r && typeof r === 'object' && _getProto(r) === _SEp) { const p = TAG_PROTOS[r.localName]; if (p) _setProto(r, p); } return r; }, set: desc.set, enumerable: desc.enumerable, configurable: true });\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "  for (const p of ['firstChild','lastChild','nextSibling','previousSibling','parentNode','parentElement']) _wrapGetter(globalThis.Node && globalThis.Node.prototype, p, false);\n"
        "  _wrapGetter(globalThis.Node && globalThis.Node.prototype, 'childNodes', true);\n"
        "  for (const p of ['firstElementChild','lastElementChild','nextElementSibling','previousElementSibling']) _wrapGetter(globalThis.Element && globalThis.Element.prototype, p, false);\n"
        "  _wrapGetter(globalThis.Element && globalThis.Element.prototype, 'children', true);\n"
        "  _wrapGetter(globalThis.Document && globalThis.Document.prototype, 'documentElement', false);\n"
        "  _wrapGetter(globalThis.document, 'documentElement', false);\n"
        "})();\n";
    std::string cls3_src;
    cls3_src.reserve(kSvgClassesPart3a.size() + kSvgClassesPart3b.size() + kSvgClassesPart3c.size());
    cls3_src.append(kSvgClassesPart3a);
    cls3_src.append(kSvgClassesPart3b);
    cls3_src.append(kSvgClassesPart3c);
    eval_boot_script(vm, cls3_src, "<gravity-svg-classes-3>");
}

/* SMIL 3.0 / SVG Animations 2 Timing, Interval & Interpolation Runtime */
static void install_svg_smil_post_boot(QuickJsVmState* vm) {
    static constexpr std::string_view kSmilPart1 =
        "(function(){\n"
        "  const G = globalThis.__gSvg, SVG_NS = G.SVG_NS, DEG2RAD = Math.PI / 180;\n"
        "  const SMIL_TAGS = new Set(['animate','set','animatetransform','animatemotion']);\n"
        "  const MAX_FINITE_TIME = 3.4028234663852886e+38;\n"
        "  const NAMED_COLORS = {\n"
        "    black:[0,0,0], white:[255,255,255], red:[255,0,0], lime:[0,255,0], blue:[0,0,255],\n"
        "    green:[0,128,0], yellow:[255,255,0], cyan:[0,255,255], aqua:[0,255,255], magenta:[255,0,255],\n"
        "    fuchsia:[255,0,255], silver:[192,192,192], gray:[128,128,128], grey:[128,128,128],\n"
        "    maroon:[128,0,0], olive:[128,128,0], purple:[128,0,128], teal:[0,128,128], navy:[0,0,128],\n"
        "    orange:[255,165,0], transparent:[0,0,0,0]\n"
        "  };\n"
        "  const _parseSmilClock = (raw) => {\n"
        "    if (raw === null || raw === undefined) return NaN;\n"
        "    const s = String(raw).trim();\n"
        "    if (!s || s === 'indefinite' || s === 'media') return NaN;\n"
        "    let m = s.match(/^([+-]?)(\\d+):([0-5]\\d):([0-5]\\d)(?:\\.(\\d+))?$/);\n"
        "    if (m) {\n"
        "      const sgn = m[1] === '-' ? -1 : 1;\n"
        "      const h = parseInt(m[2], 10), mn = parseInt(m[3], 10), sc = parseInt(m[4], 10);\n"
        "      const fr = m[5] ? parseFloat('0.' + m[5]) : 0;\n"
        "      return sgn * (h * 3600 + mn * 60 + sc + fr);\n"
        "    }\n"
        "    m = s.match(/^([+-]?)([0-5]\\d):([0-5]\\d)(?:\\.(\\d+))?$/);\n"
        "    if (m) {\n"
        "      const sgn = m[1] === '-' ? -1 : 1;\n"
        "      const mn = parseInt(m[2], 10), sc = parseInt(m[3], 10);\n"
        "      const fr = m[4] ? parseFloat('0.' + m[4]) : 0;\n"
        "      return sgn * (mn * 60 + sc + fr);\n"
        "    }\n"
        "    m = s.match(/^([+-]?)(\\d+\\.\\d+|\\.\\d+|\\d+)(h|min|s|ms)?$/);\n"
        "    if (m) {\n"
        "      const sgn = m[1] === '-' ? -1 : 1;\n"
        "      const v = parseFloat(m[2]); if (!Number.isFinite(v)) return NaN;\n"
        "      const u = m[3] || 's';\n"
        "      const sc = u === 'h' ? 3600 : (u === 'min' ? 60 : (u === 'ms' ? 0.001 : 1));\n"
        "      return sgn * v * sc;\n"
        "    }\n"
        "    return NaN;\n"
        "  };\n"
        "  const _parseDur = (el) => {\n"
        "    const raw = el.getAttribute && el.getAttribute('dur');\n"
        "    if (raw === null || raw === undefined) return Infinity;\n"
        "    const s = String(raw).trim();\n"
        "    if (!s || s === 'indefinite' || s === 'media') return Infinity;\n"
        "    const v = _parseSmilClock(s);\n"
        "    return (Number.isFinite(v) && v > 0) ? v : NaN;\n"
        "  };\n"
        "  const _parseColor = (raw, el) => {\n"
        "    const s = String(raw || '').trim();\n"
        "    if (!s) return null;\n"
        "    /* Unescape CSS backslash escapes (e.g. c\\75 rrentColor) */\n"
        "    const unesc = s.replace(/\\\\([0-9a-fA-F]{1,6})\\s?/g, (_, h) => { const cp = parseInt(h, 16); return String.fromCodePoint((cp === 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) ? 0xFFFD : cp); }).replace(/\\\\(.)/g, '$1').toLowerCase();\n"
        "    if (unesc === 'currentcolor') {\n"
        "      const cStr = G._effSvgProp(el, 'color', 'rgb(0, 0, 0)');\n"
        "      return (cStr && cStr.toLowerCase() !== 'currentcolor') ? _parseColor(cStr, null) : [0, 0, 0];\n"
        "    }\n"
        "    if (Object.prototype.hasOwnProperty.call(NAMED_COLORS, unesc)) return NAMED_COLORS[unesc].slice(0, 3);\n"
        "    let m = unesc.match(/^#([0-9a-f]{3})$/);\n"
        "    if (m) return [parseInt(m[1][0]+m[1][0],16), parseInt(m[1][1]+m[1][1],16), parseInt(m[1][2]+m[1][2],16)];\n"
        "    m = unesc.match(/^#([0-9a-f]{6})$/);\n"
        "    if (m) return [parseInt(m[1].slice(0,2),16), parseInt(m[1].slice(2,4),16), parseInt(m[1].slice(4,6),16)];\n"
        "    m = unesc.match(/^rgba?\\s*\\(\\s*([+-]?\\d*\\.?\\d+)\\s*[,\\s]\\s*([+-]?\\d*\\.?\\d+)\\s*[,\\s]\\s*([+-]?\\d*\\.?\\d+)/);\n"
        "    if (m) return [parseFloat(m[1]), parseFloat(m[2]), parseFloat(m[3])];\n"
        "    return null;\n"
        "  };\n"
        "  const _cubicBezierY = (t, x1, y1, x2, y2) => {\n"
        "    if (x1 < 0 || x1 > 1 || x2 < 0 || x2 > 1) return t;\n"
        "    let u = t;\n"
        "    for (let it = 0; it < 8; it++) {\n"
        "      const mu = 1 - u;\n"
        "      const x = 3 * mu * mu * u * x1 + 3 * mu * u * u * x2 + u * u * u;\n"
        "      const dx = 3 * mu * mu * x1 + 6 * mu * u * (x2 - x1) + 3 * u * u * (1 - x2);\n"
        "      if (Math.abs(x - t) < 1e-6 || Math.abs(dx) < 1e-9) break;\n"
        "      u = Math.max(0, Math.min(1, u - (x - t) / dx));\n"
        "    }\n"
        "    const mu = 1 - u;\n"
        "    return 3 * mu * mu * u * y1 + 3 * mu * u * u * y2 + u * u * u;\n"
        "  };\n"
        "  const _getAnimTarget = (animEl) => {\n"
        "    const href = G._readSvgHref ? G._readSvgHref(animEl) : '';\n"
        "    if (href && href.startsWith('#')) {\n"
        "      const doc = animEl.ownerDocument || globalThis.document;\n"
        "      return doc && doc.getElementById ? doc.getElementById(href.slice(1)) : null;\n"
        "    }\n"
        "    return animEl.parentElement || null;\n"
        "  };\n"
        "  const _resolveTimeList = (el, attr, defList, visited) => {\n"
        "    const raw = (attr === 'begin' && el._smilOrigBegin !== undefined) ? el._smilOrigBegin : (el.getAttribute && el.getAttribute(attr));\n"
        "    const out = [];\n"
        "    const extra = attr === 'begin' ? el._smilBeginInst : el._smilEndInst;\n"
        "    if (extra && extra.length) for (const v of extra) if (Number.isFinite(v)) out.push(v);\n"
        "    if (raw === null || raw === undefined || !String(raw).trim()) {\n"
        "      if (out.length === 0 && defList) for (const v of defList) out.push(v);\n"
        "      return out.sort((a, b) => a - b);\n"
        "    }\n"
        "    for (const part of String(raw).split(';')) {\n"
        "      const p = part.trim(); if (!p || p === 'indefinite') continue;\n"
        "      const clk = _parseSmilClock(p);\n"
        "      if (Number.isFinite(clk)) { out.push(clk); continue; }\n"
        "      const sm = p.match(/^([A-Za-z_][A-Za-z0-9_.:-]*)\\.(begin|end)(?:\\s*([+-])\\s*(.+))?$/);\n"
        "      if (sm) {\n"
        "        const doc = el.ownerDocument || globalThis.document;\n"
        "        const ref = doc && doc.getElementById ? doc.getElementById(sm[1]) : null;\n"
        "        if (ref && !visited.has(ref)) {\n"
        "          const off = sm[4] ? _parseSmilClock(sm[4].trim()) * (sm[3] === '-' ? -1 : 1) : 0;\n"
        "          if (Number.isFinite(off)) {\n"
        "            const ivs = _computeIntervals(ref, visited);\n"
        "            for (const iv of ivs) {\n"
        "              const baseT = sm[2] === 'begin' ? iv.begin : iv.end;\n"
        "              if (Number.isFinite(baseT)) {\n"
        "                const sum = baseT + off;\n"
        "                out.push(Number.isFinite(sum) ? sum : MAX_FINITE_TIME);\n"
        "              }\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return out.sort((a, b) => a - b);\n"
        "  };\n"
        "  const _computeIntervals = (el, visited = new Set()) => {\n"
        "    if (!el || visited.has(el)) return [];\n"
        "    const nv = new Set(visited); nv.add(el);\n"
        "    const dur = _parseDur(el);\n"
        "    if (Number.isNaN(dur)) return [];\n"
        "    const rcRaw = (el.getAttribute && el.getAttribute('repeatCount') || '').trim();\n"
        "    let rc = 1;\n"
        "    if (rcRaw === 'indefinite') rc = Infinity;\n"
        "    else if (rcRaw) { const n = parseFloat(rcRaw); if (!(n > 0)) return []; rc = n; }\n"
        "    const rdRaw = (el.getAttribute && el.getAttribute('repeatDur') || '').trim();\n"
        "    let rd = Infinity;\n"
        "    if (rdRaw && rdRaw !== 'indefinite') { const v = _parseSmilClock(rdRaw); if (!(v > 0)) return []; rd = v; }\n"
        "    let activeDur = (dur === Infinity || rc === Infinity) ? rd : Math.min(dur * rc, rd);\n"
        "    if (Number.isFinite(dur) && Number.isFinite(rc) && !Number.isFinite(dur * rc)) activeDur = MAX_FINITE_TIME;\n"
        "    const begins = _resolveTimeList(el, 'begin', [0], nv);\n"
        "    const ends = _resolveTimeList(el, 'end', null, nv);\n"
        "    const restart = String((el.getAttribute && el.getAttribute('restart')) || 'always').trim();\n"
        "    const ivs = [];\n"
        "    let minBegin = -Infinity;\n"
        "    for (const b of begins) {\n"
        "      if (restart === 'never' && ivs.length > 0) break;\n"
        "      if (ivs.length > 0) {\n"
        "        const prev = ivs[ivs.length - 1];\n"
        "        if (b < prev.begin) continue;\n"
        "        if (b < prev.end) {\n"
        "          if (restart === 'whenNotActive') continue;\n"
        "          prev.end = b; prev.activeDur = prev.end - prev.begin;\n"
        "          minBegin = b;\n"
        "        }\n"
        "      }\n"
        "      if (b < minBegin) continue;\n"
        "      let e = b + activeDur;\n"
        "      if (ends.length > 0) {\n"
        "        const nextE = ends.find(x => x >= b);\n"
        "        if (nextE !== undefined && nextE < e) e = nextE;\n"
        "      }\n"
        "      if (e >= b) { ivs.push({ begin: b, end: e, dur, rc, activeDur: e - b }); minBegin = e; }\n"
        "    }\n"
        "    return ivs;\n"
        "  };\n";
    static constexpr std::string_view kSmilPart2 =
        "  const _pickSmilSample = (el, t) => {\n"
        "    const ivs = _computeIntervals(el);\n"
        "    if (!ivs.length) return null;\n"
        "    const freeze = String((el.getAttribute && el.getAttribute('fill')) || 'remove').trim() === 'freeze';\n"
        "    let active = null, lastEnded = null;\n"
        "    for (const iv of ivs) {\n"
        "      if (t >= iv.begin && t < iv.end) { active = iv; break; }\n"
        "      if (t >= iv.end) lastEnded = iv;\n"
        "    }\n"
        "    if (!active) {\n"
        "      if (!freeze || !lastEnded) return null;\n"
        "      const elapsed = Math.max(0, lastEnded.end - lastEnded.begin);\n"
        "      const d = lastEnded.dur;\n"
        "      if (!Number.isFinite(d) || d <= 0) return { f: 0, iter: 0, frozen: true, beginTime: lastEnded.begin };\n"
        "      const rawIt = elapsed / d;\n"
        "      const isExactInt = Math.abs(rawIt - Math.round(rawIt)) < 1e-9 && rawIt > 0;\n"
        "      const iter = isExactInt ? Math.max(0, Math.round(rawIt) - 1) : Math.floor(rawIt);\n"
        "      const f = isExactInt ? 1 : (rawIt - Math.floor(rawIt));\n"
        "      return { f: Math.max(0, Math.min(1, f)), iter, frozen: true, beginTime: lastEnded.begin };\n"
        "    }\n"
        "    const elapsed = t - active.begin;\n"
        "    const d = active.dur;\n"
        "    if (!Number.isFinite(d) || d <= 0) return { f: 0, iter: 0, frozen: false, beginTime: active.begin };\n"
        "    const iter = Math.floor(elapsed / d);\n"
        "    const f = Math.max(0, Math.min(1, (elapsed - iter * d) / d));\n"
        "    return { f, iter, frozen: false, beginTime: active.begin };\n"
        "  };\n"
        "  const _parseValuesList = (el) => {\n"
        "    const raw = el.getAttribute && el.getAttribute('values');\n"
        "    if (raw === null || raw === undefined) return null;\n"
        "    const parts = String(raw).split(';').map(s => s.trim());\n"
        "    if (parts.length > 0 && parts[parts.length - 1] === '') parts.pop();\n"
        "    return parts.length ? parts : null;\n"
        "  };\n"
        "  const _interpNumbers = (a, b, f) => a + (b - a) * f;\n"
        "  const _toAbsPathSegs = (parsed) => {\n"
        "    const out = []; let cx = 0, cy = 0, sx = 0, sy = 0;\n"
        "    for (const rs of parsed.rawSegs) {\n"
        "      const t = rs.type, rel = (t >= 'a' && t <= 'z'), u = t.toUpperCase(), v = rs.values;\n"
        "      if (u === 'M') { const nx = rel?cx+v[0]:v[0], ny = rel?cy+v[1]:v[1]; out.push({ type:'M', values:[nx,ny] }); cx=nx; cy=ny; sx=nx; sy=ny; }\n"
        "      else if (u === 'Z') { out.push({ type:'Z', values:[] }); cx=sx; cy=sy; }\n"
        "      else if (u === 'L') { const nx = rel?cx+v[0]:v[0], ny = rel?cy+v[1]:v[1]; out.push({ type:'L', values:[nx,ny] }); cx=nx; cy=ny; }\n"
        "      else if (u === 'H') { const nx = rel?cx+v[0]:v[0]; out.push({ type:'H', values:[nx] }); cx=nx; }\n"
        "      else if (u === 'V') { const ny = rel?cy+v[0]:v[0]; out.push({ type:'V', values:[ny] }); cy=ny; }\n"
        "      else if (u === 'C') { const a = rel?[cx+v[0],cy+v[1],cx+v[2],cy+v[3],cx+v[4],cy+v[5]]:v.slice(); out.push({ type:'C', values:a }); cx=a[4]; cy=a[5]; }\n"
        "      else if (u === 'S') { const a = rel?[cx+v[0],cy+v[1],cx+v[2],cy+v[3]]:v.slice(); out.push({ type:'S', values:a }); cx=a[2]; cy=a[3]; }\n"
        "      else if (u === 'Q') { const a = rel?[cx+v[0],cy+v[1],cx+v[2],cy+v[3]]:v.slice(); out.push({ type:'Q', values:a }); cx=a[2]; cy=a[3]; }\n"
        "      else if (u === 'T') { const nx = rel?cx+v[0]:v[0], ny = rel?cy+v[1]:v[1]; out.push({ type:'T', values:[nx,ny] }); cx=nx; cy=ny; }\n"
        "      else if (u === 'A') { const nx = rel?cx+v[5]:v[5], ny = rel?cy+v[6]:v[6]; out.push({ type:'A', values:[v[0],v[1],v[2],v[3],v[4],nx,ny] }); cx=nx; cy=ny; }\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _interpPaths = (pA, pB, f) => {\n"
        "    const pa = _toAbsPathSegs(G._parsePathData(pA)), pb = _toAbsPathSegs(G._parsePathData(pB));\n"
        "    if (!pa.length || pa.length !== pb.length) return f < 0.5 ? pA : pB;\n"
        "    const out = [];\n"
        "    for (let i = 0; i < pa.length; i++) {\n"
        "      const sa = pa[i], sb = pb[i];\n"
        "      if (sa.type !== sb.type || sa.values.length !== sb.values.length) return f < 0.5 ? pA : pB;\n"
        "      if (sa.values.length === 0) { out.push(sa.type); continue; }\n"
        "      const vs = [];\n"
        "      for (let j = 0; j < sa.values.length; j++) {\n"
        "        if (sa.type === 'A' && (j === 3 || j === 4)) vs.push(f < 0.5 ? sa.values[j] : sb.values[j]);\n"
        "        else vs.push(G._fmtN(_interpNumbers(sa.values[j], sb.values[j], f)));\n"
        "      }\n"
        "      out.push(sa.type + ' ' + vs.join(' '));\n"
        "    }\n"
        "    return out.join(' ');\n"
        "  };\n"
        "  const _evalKeyframeFrac = (el, f, nVals) => {\n"
        "    if (nVals <= 1) return { i0: 0, i1: 0, segF: 0 };\n"
        "    const cm = String((el.getAttribute && el.getAttribute('calcMode')) || 'linear').trim();\n"
        "    if (cm === 'discrete') { const idx = Math.min(nVals - 1, Math.floor(f * nVals)); return { i0: idx, i1: idx, segF: 0 }; }\n"
        "    let kts = null;\n"
        "    const ktRaw = (el.getAttribute && el.getAttribute('keyTimes') || '').trim();\n"
        "    if (ktRaw && cm !== 'paced') {\n"
        "      const arr = ktRaw.split(';').map(s => parseFloat(s.trim()));\n"
        "      if (arr.length === nVals && arr.every(Number.isFinite)) kts = arr;\n"
        "    }\n"
        "    if (!kts) { kts = []; for (let k = 0; k < nVals; k++) kts.push(k / (nVals - 1)); }\n"
        "    let seg = nVals - 2;\n"
        "    for (let k = 0; k < nVals - 1; k++) { if (f <= kts[k + 1] || k === nVals - 2) { seg = k; break; } }\n"
        "    const span = kts[seg + 1] - kts[seg];\n"
        "    let segF = span > 0 ? Math.max(0, Math.min(1, (f - kts[seg]) / span)) : 0;\n"
        "    if (cm === 'spline') {\n"
        "      const ksRaw = (el.getAttribute && el.getAttribute('keySplines') || '').trim();\n"
        "      if (ksRaw) {\n"
        "        const spList = ksRaw.split(';').map(s => s.trim()).filter(Boolean);\n"
        "        if (spList.length === nVals - 1) {\n"
        "          const cs = spList[seg].split(/[\\s,]+/).map(Number);\n"
        "          if (cs.length === 4 && cs.every(Number.isFinite)) {\n"
        "            if (cs[0] < 0 || cs[0] > 1 || cs[1] < 0 || cs[1] > 1 || cs[2] < 0 || cs[2] > 1 || cs[3] < 0 || cs[3] > 1) return null;\n"
        "            segF = _cubicBezierY(segF, cs[0], cs[1], cs[2], cs[3]);\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return { i0: seg, i1: seg + 1, segF };\n"
        "  };\n"
        "  const _findTargetAnims = (targetEl, tagFilter, attrFilter) => {\n"
        "    const rootSvg = (String(targetEl.localName||'').toLowerCase() === 'svg') ? targetEl : (targetEl.ownerSVGElement || (targetEl.closest && targetEl.closest('svg')));\n"
        "    if (!rootSvg || !rootSvg.querySelectorAll) return { svg: null, anims: [] };\n"
        "    const all = rootSvg.querySelectorAll(tagFilter);\n"
        "    const out = [];\n"
        "    for (let i = 0; i < all.length; i++) {\n"
        "      const a = all[i];\n"
        "      if (_getAnimTarget(a) !== targetEl) continue;\n"
        "      if (attrFilter !== null) {\n"
        "        const an = String((a.getAttribute && a.getAttribute('attributeName')) || '').trim();\n"
        "        if (an !== attrFilter) continue;\n"
        "      }\n"
        "      out.push(a);\n"
        "    }\n"
        "    return { svg: rootSvg, anims: out };\n"
        "  };\n"
        "  const NUMERIC_ATTRS = new Set(['x','y','width','height','r','rx','ry','cx','cy','x1','y1','x2','y2','dx','dy','opacity','fill-opacity','stroke-opacity','stroke-width','stroke-dashoffset','stroke-miterlimit','offset','pathLength','startOffset','textLength','font-size','scale','k1','k2','k3','k4','divisor','bias','azimuth','elevation','surfaceScale','diffuseConstant','specularConstant','specularExponent','seed','slope','intercept','amplitude','exponent']);\n"
        "  const _fmtRgb = c => 'rgb(' + Math.max(0, Math.min(255, Math.round(c[0]))) + ', ' + Math.max(0, Math.min(255, Math.round(c[1]))) + ', ' + Math.max(0, Math.min(255, Math.round(c[2]))) + ')';\n"
        "  const _smilEvalAttr = (targetEl, attrName) => {\n"
        "    if (!targetEl || targetEl.nodeType !== 1 || targetEl.namespaceURI !== SVG_NS) return undefined;\n"
        "    const { svg, anims } = _findTargetAnims(targetEl, 'animate,set', attrName);\n"
        "    if (!svg || !anims.length) return undefined;\n"
        "    const t = svg.getCurrentTime ? svg.getCurrentTime() : 0;\n"
        "    const isColorAttr = (attrName === 'fill' || attrName === 'stroke' || attrName === 'stop-color' || attrName === 'color' || attrName === 'flood-color' || attrName === 'lighting-color');\n"
        "    const isNumericAttr = NUMERIC_ATTRS.has(attrName);\n"
        "    let curVal = undefined, curRgb = null, curNum = null, curUnit = '';\n"
        "    const initBase = () => {\n"
        "      if (curVal !== undefined) return;\n"
        "      const baseRaw = (targetEl.getAttribute && targetEl.getAttribute(attrName)) || (isColorAttr ? G._effSvgProp(targetEl, attrName, 'rgb(0, 0, 0)') : '0');\n"
        "      curVal = baseRaw;\n"
        "      if (isColorAttr) curRgb = _parseColor(baseRaw, targetEl) || [0, 0, 0];\n"
        "      else { const pl = G._parseLen(baseRaw); if (pl) { curNum = pl.val; curUnit = pl.unitStr || ''; } }\n"
        "    };\n"
        "    let applied = false;\n"
        "    const activeEntries = [];\n"
        "    for (let idx = 0; idx < anims.length; idx++) {\n"
        "      const smp = _pickSmilSample(anims[idx], t);\n"
        "      if (smp) activeEntries.push({ a: anims[idx], smp, idx });\n"
        "    }\n"
        "    activeEntries.sort((u, v) => (u.smp.beginTime - v.smp.beginTime) || (u.idx - v.idx));\n"
        "    for (const { a, smp } of activeEntries) {\n"
        "      const lt = String(a.localName || '').toLowerCase();\n"
        "      if (lt === 'set') {\n"
        "        const to = a.getAttribute('to');\n"
        "        if (to !== null) {\n"
        "          const trimmed = to.trim();\n"
        "          if (isColorAttr) { const c = _parseColor(trimmed, targetEl); if (!c) continue; curRgb = c; curVal = _fmtRgb(c); }\n"
        "          else if (isNumericAttr) { if (!G._parseLen(trimmed)) continue; curVal = trimmed; }\n"
        "          else { curVal = trimmed; }\n"
        "          applied = true;\n"
        "        }\n"
        "        continue;\n"
        "      }\n"
        "      const vals = _parseValuesList(a);\n"
        "      const fromA = a.getAttribute('from'), toA = a.getAttribute('to'), byA = a.getAttribute('by');\n"
        "      const additive = String(a.getAttribute('additive') || 'replace').trim() === 'sum';\n"
        "      const accum = String(a.getAttribute('accumulate') || 'none').trim() === 'sum';\n"
        "      let list = vals;\n"
        "      let isToAnim = false, isByAnim = false;\n"
        "      if (!list) {\n"
        "        if (fromA !== null && toA !== null) list = [fromA.trim(), toA.trim()];\n"
        "        else if (fromA !== null && byA !== null) { list = [fromA.trim(), byA.trim()]; isByAnim = true; }\n"
        "        else if (toA !== null) { initBase(); list = [String(curVal || '0'), toA.trim()]; isToAnim = true; }\n"
        "        else if (byA !== null) { list = ['0', byA.trim()]; isByAnim = true; }\n"
        "      }\n"
        "      if (!list || !list.length) continue;\n"
        "      if (isColorAttr && !list.every(item => _parseColor(item, targetEl) !== null)) continue;\n"
        "      if (isNumericAttr && !list.every(item => G._parseLen(item) !== null)) continue;\n"
        "      const kf = _evalKeyframeFrac(a, smp.f, list.length);\n"
        "      if (!kf) continue;\n"
        "      const v0 = list[kf.i0], v1 = list[kf.i1];\n"
        "      if (attrName === 'd') {\n"
        "        const p0 = G._parsePathData(v0), p1 = G._parsePathData(v1);\n"
        "        if (isByAnim) { if (!p0.rawSegs.length || !p1.rawSegs.length) continue; }\n"
        "        else if (!p0.rawSegs.length || !p1.rawSegs.length) {\n"
        "          const picked = (kf.segF < 0.5 && !isToAnim) ? v0 : v1;\n"
        "          const pp = (picked === v0) ? p0 : p1;\n"
        "          curVal = pp.rawSegs.length ? picked : '';\n"
        "          applied = true;\n"
        "          continue;\n"
        "        }\n"
        "        curVal = _interpPaths(v0, v1, kf.segF);\n"
        "        applied = true;\n"
        "      } else if (isColorAttr) {\n"
        "        const c0 = _parseColor(v0, targetEl), c1 = _parseColor(v1, targetEl);\n"
        "        if (!c0 || !c1) continue;\n"
        "        const endC = isByAnim ? [c0[0]+c1[0], c0[1]+c1[1], c0[2]+c1[2]] : c1;\n"
        "        let r = _interpNumbers(c0[0], endC[0], kf.segF), g = _interpNumbers(c0[1], endC[1], kf.segF), b = _interpNumbers(c0[2], endC[2], kf.segF);\n"
        "        if (accum && smp.iter > 0) {\n"
        "          const lastC = _parseColor(list[list.length - 1], targetEl) || endC;\n"
        "          r += lastC[0] * smp.iter; g += lastC[1] * smp.iter; b += lastC[2] * smp.iter;\n"
        "        }\n"
        "        if (additive || (isByAnim && fromA === null)) { initBase(); const br = curRgb || [0,0,0]; curRgb = [br[0] + r, br[1] + g, br[2] + b]; }\n"
        "        else curRgb = [r, g, b];\n"
        "        curVal = _fmtRgb(curRgb);\n"
        "        applied = true;\n"
        "      } else {\n"
        "        const p0 = G._parseLen(v0), p1 = G._parseLen(v1);\n"
        "        if (p0 && p1) {\n"
        "          const endN = isByAnim ? (p0.val + p1.val) : p1.val;\n"
        "          let val = _interpNumbers(p0.val, endN, kf.segF);\n"
        "          if (accum && smp.iter > 0) { const pl = G._parseLen(list[list.length - 1]); if (pl) val += pl.val * smp.iter; }\n"
        "          if (additive || (isByAnim && fromA === null)) { initBase(); curNum = (curNum || 0) + val; }\n"
        "          else { curNum = val; curUnit = p1.unitStr || p0.unitStr || ''; }\n"
        "          curVal = G._fmtN(curNum) + curUnit;\n"
        "          applied = true;\n"
        "        } else if (!isNumericAttr) {\n"
        "          curVal = (kf.segF < 0.5 && !isToAnim) ? v0 : v1;\n"
        "          applied = true;\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return applied ? curVal : undefined;\n"
        "  };\n";
    static constexpr std::string_view kSmilPart3 =
        "  const _smilMotionMatrix = (targetEl) => {\n"
        "    if (!targetEl || targetEl.nodeType !== 1 || targetEl.namespaceURI !== SVG_NS) return null;\n"
        "    const { svg, anims } = _findTargetAnims(targetEl, 'animateMotion,animateTransform,animatemotion,animatetransform', null);\n"
        "    if (!svg || !anims.length) return null;\n"
        "    const t = svg.getCurrentTime ? svg.getCurrentTime() : 0;\n"
        "    let out = null;\n"
        "    for (const a of anims) {\n"
        "      const smp = _pickSmilSample(a, t);\n"
        "      if (!smp) continue;\n"
        "      const lt = String(a.localName || '').toLowerCase();\n"
        "      if (lt === 'animatemotion') {\n"
        "        let pathData = null;\n"
        "        const mpath = a.querySelector ? a.querySelector('mpath') : null;\n"
        "        if (mpath) {\n"
        "          const href = G._readSvgHref ? G._readSvgHref(mpath) : '';\n"
        "          if (href && href.startsWith('#')) {\n"
        "            const doc = a.ownerDocument || globalThis.document;\n"
        "            const ref = doc && doc.getElementById ? doc.getElementById(href.slice(1)) : null;\n"
        "            if (ref) pathData = G._shapeToPath(ref);\n"
        "          }\n"
        "        }\n"
        "        if (!pathData) {\n"
        "          const pa = a.getAttribute('path');\n"
        "          if (pa) pathData = G._parsePathData(pa);\n"
        "        }\n"
        "        if (!pathData) {\n"
        "          const vals = _parseValuesList(a);\n"
        "          const fromA = a.getAttribute('from'), toA = a.getAttribute('to'), byA = a.getAttribute('by');\n"
        "          const pts = vals || ((fromA !== null && toA !== null) ? [fromA, toA] : (byA !== null ? ['0 0', byA] : null));\n"
        "          if (pts && pts.length) {\n"
        "            const parsedPts = pts.map(s => (s.match(/[+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?/gi) || []).map(Number));\n"
        "            if (parsedPts.every(p => p.length >= 2)) {\n"
        "              let dStr = 'M ' + parsedPts[0][0] + ' ' + parsedPts[0][1];\n"
        "              for (let k = 1; k < parsedPts.length; k++) dStr += ' L ' + parsedPts[k][0] + ' ' + parsedPts[k][1];\n"
        "              pathData = G._parsePathData(dStr);\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "        if (!pathData || (!pathData.segs.length && (!pathData.subpaths || !pathData.subpaths.length))) continue;\n"
        "        let tot = 0; for (const sg of pathData.segs) tot += G._segLen(sg);\n"
        "        const ev = G._evalPathAtDist(pathData, smp.f * tot, null);\n"
        "        if (!ev) continue;\n"
        "        let tx = ev.x, ty = ev.y;\n"
        "        const accum = String(a.getAttribute('accumulate') || 'none').trim() === 'sum';\n"
        "        if (accum && smp.iter > 0) {\n"
        "          const endEv = G._evalPathAtDist(pathData, tot, null);\n"
        "          if (endEv) { tx += endEv.x * smp.iter; ty += endEv.y * smp.iter; }\n"
        "        }\n"
        "        const rotAttr = String(a.getAttribute('rotate') || '0').trim();\n"
        "        let angDeg = 0;\n"
        "        if (rotAttr === 'auto') angDeg = tot > 1e-9 ? ev.deg : 0;\n"
        "        else if (rotAttr === 'auto-reverse') angDeg = (tot > 1e-9 ? ev.deg : 0) + 180;\n"
        "        else if (/^[+-]?(?:\\d+\\.\\d+|\\.\\d+|\\d+)(?:e[+-]?\\d+)?$/i.test(rotAttr)) { const n = parseFloat(rotAttr); if (Number.isFinite(n)) angDeg = n; }\n"
        "        const rad = angDeg * DEG2RAD, cs = Math.cos(rad), sn = Math.sin(rad);\n"
        "        const mm = new DOMMatrix([cs, sn, -sn, cs, tx, ty]);\n"
        "        out = out ? out.multiply(mm) : mm;\n"
        "      }\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  G._smilEvalAttr = _smilEvalAttr;\n"
        "  G._smilMotionMatrix = _smilMotionMatrix;\n"
        "  const _syncDomBegin = (an) => {\n"
        "    if (!an || !an.setAttribute || an._smilOrigBegin === undefined) return;\n"
        "    const orig = an._smilOrigBegin;\n"
        "    if (orig !== null && String(orig).trim() !== 'indefinite') return;\n"
        "    if (an._smilBeginInst && an._smilBeginInst.length) {\n"
        "      const lastT = an._smilBeginInst[an._smilBeginInst.length - 1];\n"
        "      if (Number.isFinite(lastT)) an.setAttribute('begin', String(lastT) + 's');\n"
        "    } else {\n"
        "      if (orig === null) an.removeAttribute('begin');\n"
        "      else an.setAttribute('begin', orig);\n"
        "    }\n"
        "  };\n"
        "  /* Wire SVGAnimationElement.getStartTime / getSimpleDuration / beginElement / events */\n"
        "  const SAE = globalThis.SVGAnimationElement;\n"
        "  if (SAE && SAE.prototype) {\n"
        "    Object.defineProperty(SAE.prototype, 'targetElement', { get(){ return _getAnimTarget(this); }, enumerable: true, configurable: true });\n"
        "    SAE.prototype.getStartTime = function(){\n"
        "      const svg = this.ownerSVGElement || (this.closest && this.closest('svg'));\n"
        "      const t = svg && svg.getCurrentTime ? svg.getCurrentTime() : 0;\n"
        "      const ivs = _computeIntervals(this);\n"
        "      for (const iv of ivs) { if (t < iv.end) return iv.begin; }\n"
        "      throw new DOMException('No current interval', 'InvalidStateError');\n"
        "    };\n"
        "    SAE.prototype.getSimpleDuration = function(){\n"
        "      const d = _parseDur(this);\n"
        "      if (!Number.isFinite(d) || !(d > 0)) throw new DOMException('NotSupportedError', 'NotSupportedError');\n"
        "      return Math.fround(d);\n"
        "    };\n"
        "    SAE.prototype.beginElementAt = function(off){\n"
        "      const svg = this.ownerSVGElement || (this.closest && this.closest('svg'));\n"
        "      const cur = svg && svg.getCurrentTime ? svg.getCurrentTime() : 0;\n"
        "      const bt = cur + (Number(off) || 0);\n"
        "      if (!Number.isFinite(bt)) return;\n"
        "      if (this._smilOrigBegin === undefined) {\n"
        "        this._smilOrigBegin = (this.hasAttribute && this.hasAttribute('begin')) ? this.getAttribute('begin') : null;\n"
        "      }\n"
        "      if (!this._smilBeginInst) this._smilBeginInst = [];\n"
        "      this._smilBeginInst.push(bt);\n"
        "      _syncDomBegin(this);\n"
        "    };\n"
        "    SAE.prototype.beginElement = function(){ this.beginElementAt(0); };\n"
        "    SAE.prototype.endElementAt = function(off){\n"
        "      const svg = this.ownerSVGElement || (this.closest && this.closest('svg'));\n"
        "      const cur = svg && svg.getCurrentTime ? svg.getCurrentTime() : 0;\n"
        "      if (!this._smilEndInst) this._smilEndInst = [];\n"
        "      this._smilEndInst.push(cur + (Number(off) || 0));\n"
        "    };\n"
        "    SAE.prototype.endElement = function(){ this.endElementAt(0); };\n"
        "    for (const [evName, propName] of [['beginEvent','onbegin'],['endEvent','onend'],['repeatEvent','onrepeat']]) {\n"
        "      Object.defineProperty(SAE.prototype, propName, {\n"
        "        get(){ return this['_' + propName] || null; },\n"
        "        set(fn){\n"
        "          if (this['_' + propName + '_w']) this.removeEventListener(evName, this['_' + propName + '_w']);\n"
        "          this['_' + propName] = (typeof fn === 'function') ? fn : null;\n"
        "          if (typeof fn === 'function') { this['_' + propName + '_w'] = fn; this.addEventListener(evName, fn); }\n"
        "        },\n"
        "        enumerable: true, configurable: true\n"
        "      });\n"
        "    }\n"
        "    const _origDispatch = globalThis.EventTarget && globalThis.EventTarget.prototype && globalThis.EventTarget.prototype.dispatchEvent;\n"
        "    if (_origDispatch) {\n"
        "      globalThis.EventTarget.prototype.dispatchEvent = function(ev){\n"
        "        if (this instanceof SAE && ev && ev.type) {\n"
        "          const attrMap = { beginEvent:'onbegin', endEvent:'onend', repeatEvent:'onrepeat' };\n"
        "          const ap = attrMap[ev.type];\n"
        "          if (ap && !this['_' + ap] && this.hasAttribute && this.hasAttribute(ap)) {\n"
        "            try { const fn = new Function('evt', this.getAttribute(ap)); this[ap] = fn; } catch(_){}\n"
        "          }\n"
        "        }\n"
        "        return _origDispatch.call(this, ev);\n"
        "      };\n"
        "    }\n"
        "  }\n"
        "  if (globalThis.SVGSVGElement && globalThis.SVGSVGElement.prototype) {\n"
        "    const _origSetCT = globalThis.SVGSVGElement.prototype.setCurrentTime;\n"
        "    globalThis.SVGSVGElement.prototype.setCurrentTime = function(sec){\n"
        "      const prev = this.getCurrentTime ? this.getCurrentTime() : 0;\n"
        "      const next = Number(sec);\n"
        "      if (Number.isFinite(next) && next < prev && this.querySelectorAll) {\n"
        "        const anims = this.querySelectorAll('animate,set,animateTransform,animateMotion');\n"
        "        for (let i = 0; i < anims.length; i++) {\n"
        "          const an = anims[i];\n"
        "          if (an._smilBeginInst && an._smilBeginInst.length) {\n"
        "            const ivs = _computeIntervals(an);\n"
        "            const freeze = String((an.getAttribute && an.getAttribute('fill')) || 'remove').trim() === 'freeze';\n"
        "            let activeIv = null;\n"
        "            for (const iv of ivs) { if (prev >= iv.begin && (prev < iv.end || freeze)) activeIv = iv; }\n"
        "            if (activeIv && next >= activeIv.begin) {\n"
        "              an._smilBeginInst = [activeIv.begin];\n"
        "            } else {\n"
        "              an._smilBeginInst = null; an._smilEndInst = null;\n"
        "            }\n"
        "            _syncDomBegin(an);\n"
        "          } else {\n"
        "            an._smilEndInst = null;\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "      return _origSetCT.call(this, sec);\n"
        "    };\n"
        "  }\n"
        "  const _smilClassRuleProp = (el, animCls, prop) => {\n"
        "    const doc = el && el.ownerDocument; if (!doc || !doc.querySelectorAll) return undefined;\n"
        "    const clsSet = new Set(String(animCls || '').trim().split(/\\s+/).filter(Boolean));\n"
        "    if (!clsSet.size) return undefined;\n"
        "    let win = undefined;\n"
        "    for (const st of doc.querySelectorAll('style')) {\n"
        "      const txt = st.textContent || '';\n"
        "      const rx = /([^{}]+)\\{([^{}]*)\\}/g; let m;\n"
        "      while ((m = rx.exec(txt)) !== null) {\n"
        "        const sel = m[1].trim();\n"
        "        const cm = sel.match(/^\\.([A-Za-z_-][A-Za-z0-9_-]*)$/); if (!cm || !clsSet.has(cm[1])) continue;\n"
        "        for (const decl of m[2].split(';')) {\n"
        "          const ci = decl.indexOf(':'); if (ci <= 0) continue;\n"
        "          if (decl.slice(0, ci).trim().toLowerCase() === prop) win = decl.slice(ci + 1).trim();\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    if (win !== undefined && (prop === 'fill' || prop === 'stroke' || prop === 'color' || prop === 'stop-color')) {\n"
        "      const c = _parseColor(win, el); if (c) return _fmtRgb(c);\n"
        "    }\n"
        "    return win;\n"
        "  };\n"
        "  /* Wrap getComputedStyle to reflect SMIL-animated SVG presentation/CSS properties */\n"
        "  if (typeof globalThis.getComputedStyle === 'function') {\n"
        "    const _origGCS = globalThis.getComputedStyle;\n"
        "    G._origGetComputedStyle = _origGCS;\n"
        "    let _inSmilGcs = false;\n"
        "    globalThis.getComputedStyle = function(el, pseudo){\n"
        "      const cs = _origGCS.call(this, el, pseudo);\n"
        "      if (_inSmilGcs) return cs;\n"
        "      if (!pseudo && el && el.nodeType === 1 && el.namespaceURI === SVG_NS && cs) {\n"
        "        const _SMIL_INH = new Set(['fill','stroke','color','visibility','fill-opacity','stroke-opacity','stroke-width','font-size']);\n"
        "        const _nodeHasAnim = nd => !!(nd && ((nd.querySelector && nd.querySelector('animate,set')) || (nd.id && nd.ownerSVGElement && nd.ownerSVGElement.querySelector && nd.ownerSVGElement.querySelector('animate,set'))));\n"
        "        const ownAnim = _nodeHasAnim(el);\n"
        "        const parAnim = !!(el.parentElement && el.parentElement.namespaceURI === SVG_NS && _nodeHasAnim(el.parentElement));\n"
        "        if (ownAnim || parAnim) {\n"
        "          const _evalProp = (kebab) => {\n"
        "            if (_inSmilGcs) return undefined;\n"
        "            _inSmilGcs = true;\n"
        "            try {\n"
        "              if (ownAnim) {\n"
        "                const sv = _smilEvalAttr(el, kebab);\n"
        "                if (sv !== undefined) return kebab === 'd' ? (sv ? ('path(\"' + sv + '\")') : 'none') : sv;\n"
        "              }\n"
        "              if (parAnim && _SMIL_INH.has(kebab)) {\n"
        "                const psv = _smilEvalAttr(el.parentElement, kebab);\n"
        "                if (psv !== undefined) return psv;\n"
        "              }\n"
        "              const ac = _smilEvalAttr(el, 'class');\n"
        "              if (ac !== undefined) {\n"
        "                const cv = _smilClassRuleProp(el, ac, kebab);\n"
        "                if (cv !== undefined) return cv;\n"
        "                if (ac === '' && (kebab === 'fill' || kebab === 'stroke')) return kebab === 'fill' ? 'rgb(0, 0, 0)' : 'none';\n"
        "              }\n"
        "              return undefined;\n"
        "            } finally { _inSmilGcs = false; }\n"
        "          };\n"
        "          return new Proxy(cs, {\n"
        "            get(t, p){\n"
        "              if (p === 'getPropertyValue') return (prop) => {\n"
        "                const ev = _evalProp(String(prop).toLowerCase());\n"
        "                if (ev !== undefined) return ev;\n"
        "                return t.getPropertyValue(prop);\n"
        "              };\n"
        "              if (typeof p === 'string' && p !== 'length' && p !== 'cssText') {\n"
        "                const kebab = p.replace(/[A-Z]/g, c => '-' + c.toLowerCase());\n"
        "                const ev = _evalProp(kebab);\n"
        "                if (ev !== undefined) return ev;\n"
        "              }\n"
        "              const v = Reflect.get(t, p, t);\n"
        "              return typeof v === 'function' ? v.bind(t) : v;\n"
        "            }\n"
        "          });\n"
        "        }\n"
        "      }\n"
        "      return cs;\n"
        "    };\n"
        "  }\n"
        "})();\n";
    std::string smil_src;
    smil_src.reserve(kSmilPart1.size() + kSmilPart2.size() + kSmilPart3.size());
    smil_src.append(kSmilPart1);
    smil_src.append(kSmilPart2);
    smil_src.append(kSmilPart3);
    eval_boot_script(vm, smil_src, "<gravity-svg-smil>");
}

/* URL.createObjectURL / revokeObjectURL / toPrimitive */
void append_svg_url_boot_blob_url_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.URL) {\n"
        "    const objUrls = new Map(); let nextBlobId = 1;\n"
        "    globalThis.URL.createObjectURL = b => { let s=''; if(b&&b._bytes){ for(let i=0;i<b._bytes.length;i++) s+=String.fromCharCode(b._bytes[i]); } const u='data:'+(b&&b.type?b.type:'application/octet-stream')+';base64,'+btoa(s); const k='blob:https://wpt.test/'+(nextBlobId++); objUrls.set(k, u); return k; };\n"
        "    globalThis.URL.revokeObjectURL = k => objUrls.delete(String(k));\n"
        "  }\n"
        "  if (globalThis.URL && globalThis.URL.prototype) {\n"
        "    Object.defineProperty(globalThis.URL.prototype, Symbol.toPrimitive, { value(){ return String(this.href || ''); }, configurable: true });\n"
        "  }\n";
    out.append(kChunk);
}

/* URLSearchParams iterator methods (WebIDL §3.7.7 live value iterator) */
void append_svg_url_boot_usp_iter_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.URLSearchParams && globalThis.URLSearchParams.prototype) {\n"
        "    const usp = globalThis.URLSearchParams.prototype;\n"
        "    usp.entries = function*(){ for (let i = 0; i < this.size; i++) { const e = this._entryAt(i); if (e !== undefined) yield e; } };\n"
        "    usp.keys = function*(){ for (let i = 0; i < this.size; i++) { const e = this._entryAt(i); if (e !== undefined) yield e[0]; } };\n"
        "    usp.values = function*(){ for (let i = 0; i < this.size; i++) { const e = this._entryAt(i); if (e !== undefined) yield e[1]; } };\n"
        "    usp[Symbol.iterator] = usp.entries;\n"
        "  }\n";
    out.append(kChunk);
}

/* SVGElement minimal core class (full SVG 2 hierarchy installed in install_svg_url_post_boot) */
void append_svg_url_boot_svg_core_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  globalThis.SVGElement = class SVGElement extends globalThis.Element {};\n";
    out.append(kChunk);
}

/* Retained symbol hook; SVG geometry installed in install_svg_url_post_boot */
void append_svg_url_boot_svg_geom_js(std::string&) {}

/* Retained symbol hook; SVG SMIL/viewBox installed in install_svg_url_post_boot */
void append_svg_url_boot_svg_smil_viewbox_js(std::string&) {}

/* HTMLAnchorElement/HTMLAreaElement URL decomposition properties (WHATWG HTML §4.6.4) */
void append_svg_url_boot_link_url_props_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  const _resolveLinkBase = (el) => {\n"
        "    const d = (el && el.ownerDocument) || globalThis.document;\n"
        "    const docU = (d && d.URL) ? String(d.URL) : (globalThis._gravityCurHref ? globalThis._gravityCurHref() : 'about:blank');\n"
        "    if (d && d.querySelector) {\n"
        "      const b = d.querySelector('base[href]');\n"
        "      if (b) {\n"
        "        const rawB = b.getAttributeNS ? b.getAttributeNS(null, 'href') : b.getAttribute('href');\n"
        "        if (rawB !== null) { try { return new globalThis.URL(rawB, docU).href; } catch(_) {} }\n"
        "      }\n"
        "    }\n"
        "    return docU;\n"
        "  };\n"
        "  const _parseLinkUrl = (el) => {\n"
        "    const has = el.hasAttributeNS ? el.hasAttributeNS(null, 'href') : el.hasAttribute('href');\n"
        "    if (!has) return { has: false, raw: '', url: null };\n"
        "    const raw = (el.getAttributeNS ? el.getAttributeNS(null, 'href') : el.getAttribute('href')) || '';\n"
        "    try { return { has: true, raw, url: new globalThis.URL(raw, _resolveLinkBase(el)) }; }\n"
        "    catch(_) { return { has: true, raw, url: null }; }\n"
        "  };\n"
        "  const _linkUrlProp = part => ({\n"
        "    get(){\n"
        "      const r = _parseLinkUrl(this);\n"
        "      if (part === 'href') return r.url ? r.url.href : r.raw;\n"
        "      if (!r.url) return part === 'protocol' ? ':' : '';\n"
        "      return r.url[part];\n"
        "    },\n"
        "    set(v){\n"
        "      const s = String(v);\n"
        "      if (part === 'href') { this.setAttributeNS(null, 'href', s); return; }\n"
        "      if (part === 'origin') return;\n"
        "      const r = _parseLinkUrl(this);\n"
        "      if (!r.url) return;\n"
        "      try { r.url[part] = s; this.setAttributeNS(null, 'href', r.url.href); } catch(_) {}\n"
        "    },\n"
        "    enumerable: true, configurable: true\n"
        "  });\n"
        "  for (const ap of [globalThis.HTMLAnchorElement && globalThis.HTMLAnchorElement.prototype, globalThis.HTMLAreaElement && globalThis.HTMLAreaElement.prototype]) {\n"
        "    if (ap) {\n"
        "      for (const part of ['href','origin','protocol','username','password','host','hostname','port','pathname','search','hash']) {\n"
        "        Object.defineProperty(ap, part, _linkUrlProp(part));\n"
        "      }\n"
        "      ap.toString = function(){ return this.href; };\n"
        "    }\n"
        "  }\n";
    out.append(kChunk);
}

} /* namespace gravity::qjs */
