#include "quickjs_internal.hpp"

namespace gravity::qjs {

namespace {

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

JSValue make_url_search_params_js(JSContext* ctx,
                                  QuickJsVmState* vm,
                                  GravityUrlSearchParams* p,
                                  bool owned,
                                  JSValueConst owner_url) {
    if (p == nullptr) return JS_ThrowTypeError(ctx, "OOM");
    JSValue obj = JS_NewObjectClass(ctx, vm->params_class_id);
    JS_SetOpaque(obj, new JsParamsWrap{p, owned});
    if (!JS_IsUndefined(owner_url)) {
        /* Pin parent URL object so live_params cannot dangle across GC cycles. */
        (void)JS_DefinePropertyValueStr(
            ctx, obj, "_gravityOwnerUrl", JS_DupValue(ctx, owner_url), 0);
    }
    auto p_get = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NULL;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_NULL;
        const std::string nm = js_to_std_string(c, av[0]);
        GravityStrSpan sp{};
        if (!gravity_url_search_params_get(pw->params, nm.data(), nm.size(), &sp)) return JS_NULL;
        return JS_NewStringLen(c, sp.data ? sp.data : "", sp.length);
    };
    auto p_get_all = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        JSValue arr = JS_NewArray(c);
        if (ac < 1) return arr;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return arr;
        const std::string nm = js_to_std_string(c, av[0]);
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
    };
    auto p_has = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_FALSE;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_FALSE;
        const std::string nm = js_to_std_string(c, av[0]);
        if (ac >= 2 && !JS_IsUndefined(av[1])) {
            const std::string val = js_to_std_string(c, av[1]);
            return JS_NewBool(
                c, gravity_url_search_params_has_value(
                       pw->params, nm.data(), nm.size(), val.data(), val.size()));
        }
        return JS_NewBool(c, gravity_url_search_params_has(pw->params, nm.data(), nm.size()));
    };
    auto p_set = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_UNDEFINED;
        const std::string nm = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        gravity_url_search_params_set(pw->params, nm.data(), nm.size(), val.data(), val.size());
        return JS_UNDEFINED;
    };
    auto p_append = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_UNDEFINED;
        const std::string nm = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        gravity_url_search_params_append(pw->params, nm.data(), nm.size(), val.data(), val.size());
        return JS_UNDEFINED;
    };
    auto p_delete = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_UNDEFINED;
        const std::string nm = js_to_std_string(c, av[0]);
        if (ac >= 2 && !JS_IsUndefined(av[1])) {
            const std::string val = js_to_std_string(c, av[1]);
            gravity_url_search_params_delete_value(
                pw->params, nm.data(), nm.size(), val.data(), val.size());
        } else {
            gravity_url_search_params_delete(pw->params, nm.data(), nm.size());
        }
        return JS_UNDEFINED;
    };
    auto p_sort = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw != nullptr && pw->params != nullptr) gravity_url_search_params_sort(pw->params);
        return JS_UNDEFINED;
    };
    auto p_str = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_NewString(c, "");
        GravityOwnedBuffer ob{};
        gravity_url_search_params_to_string(pw->params, nullptr, &ob);
        JSValue r = JS_NewStringLen(
            c, ob.data ? reinterpret_cast<const char*>(ob.data) : "", ob.length);
        gravity_owned_buffer_free(&ob);
        return r;
    };
    auto p_entries_arr = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        JSValue arr = JS_NewArray(c);
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return arr;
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
    };
    auto p_size = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        return JS_NewUint32(
            c, (pw != nullptr && pw->params != nullptr)
                   ? static_cast<uint32_t>(gravity_url_search_params_count(pw->params))
                   : 0U);
    };
    auto p_foreach = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1 || !JS_IsFunction(c, av[0])) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr || pw->params == nullptr) return JS_UNDEFINED;
        JSValueConst this_arg = (ac >= 2) ? av[1] : JS_UNDEFINED;
        const size_t n = gravity_url_search_params_count(pw->params);
        for (size_t i = 0U; i < n; ++i) {
            const GravityStrSpan ks = gravity_url_search_params_name_at(pw->params, i);
            const GravityStrSpan vs = gravity_url_search_params_value_at(pw->params, i);
            JSValue args[3] = {
                JS_NewStringLen(c, vs.data ? vs.data : "", vs.length),
                JS_NewStringLen(c, ks.data ? ks.data : "", ks.length),
                JS_DupValue(c, tv)};
            JSValue r = JS_Call(c, av[0], this_arg, 3, args);
            for (int k = 0; k < 3; ++k) JS_FreeValue(c, args[k]);
            if (JS_IsException(r)) return r;
            JS_FreeValue(c, r);
        }
        return JS_UNDEFINED;
    };
    JS_SetPropertyStr(ctx, obj, "get", JS_NewCFunction(ctx, p_get, "get", 1));
    JS_SetPropertyStr(ctx, obj, "getAll", JS_NewCFunction(ctx, p_get_all, "getAll", 1));
    JS_SetPropertyStr(ctx, obj, "has", JS_NewCFunction(ctx, p_has, "has", 2));
    JS_SetPropertyStr(ctx, obj, "set", JS_NewCFunction(ctx, p_set, "set", 2));
    JS_SetPropertyStr(ctx, obj, "append", JS_NewCFunction(ctx, p_append, "append", 2));
    JS_SetPropertyStr(ctx, obj, "delete", JS_NewCFunction(ctx, p_delete, "delete", 2));
    JS_SetPropertyStr(ctx, obj, "sort", JS_NewCFunction(ctx, p_sort, "sort", 0));
    JS_SetPropertyStr(ctx, obj, "toString", JS_NewCFunction(ctx, p_str, "toString", 0));
    JS_SetPropertyStr(ctx, obj, "_entries", JS_NewCFunction(ctx, p_entries_arr, "_entries", 0));
    JS_SetPropertyStr(ctx, obj, "forEach", JS_NewCFunction(ctx, p_foreach, "forEach", 2));
    JSAtom sz_atom = JS_NewAtom(ctx, "size");
    (void)JS_DefinePropertyGetSet(
        ctx, obj, sz_atom, JS_NewCFunction(ctx, p_size, "get size", 0), JS_UNDEFINED,
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, sz_atom);
    return obj;
}

JSValue js_url_to_string(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    JSValue h = JS_GetPropertyStr(ctx, this_val, "href");
    if (JS_IsUndefined(h) || JS_IsNull(h)) {
        JS_FreeValue(ctx, h);
        return JS_NewString(ctx, "");
    }
    return h;
}

JSValue js_url_get_href(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_href(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_href(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, av[0]);
    (void)gravity_url_set_href(uw->url, s.data(), s.size());
    return JS_UNDEFINED;
}
JSValue js_url_get_protocol(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_scheme(uw->url);
    if (sp.data == nullptr || sp.length == 0U) return JS_NewString(ctx, "");
    std::string proto(sp.data, sp.length);
    if (proto.back() != ':') proto.push_back(':');
    return JS_NewStringLen(ctx, proto.data(), proto.size());
}
JSValue js_url_set_protocol(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_protocol(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_username(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_username(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_username(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_username(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_password(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_password(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_password(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_password(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_host(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_host(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_host(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_host(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_hostname(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_hostname(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_hostname(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_hostname(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_port(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr || !gravity_url_has_port(uw->url)) {
        return JS_NewString(ctx, "");
    }
    const std::string ps = std::to_string(gravity_url_port(uw->url));
    return JS_NewStringLen(ctx, ps.data(), ps.size());
}
JSValue js_url_set_port(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_port(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_pathname(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_pathname(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_pathname(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_pathname(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_search(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_search(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_search(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_search(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_hash(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_url_hash(uw->url);
    return JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length);
}
JSValue js_url_set_hash(JSContext* ctx, JSValueConst tv, int ac, JSValueConst* av) {
    if (ac < 1) return JS_UNDEFINED;
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw != nullptr && uw->url != nullptr) {
        const std::string s = js_to_std_string(ctx, av[0]);
        (void)gravity_url_set_hash(uw->url, s.data(), s.size());
    }
    return JS_UNDEFINED;
}
JSValue js_url_get_origin(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_NewString(ctx, "null");
    /* WHATWG URL §6.1: serialize URL origin tuple as "scheme://host[:port]" or "null" for opaque origins. */
    const GravityOrigin orig = gravity_url_origin(uw->url);
    std::string orig_s = "null";
    if (!orig.is_opaque && orig.scheme.data != nullptr && orig.scheme.length > 0U &&
        orig.host.data != nullptr && orig.host.length > 0U) {
        orig_s.assign(orig.scheme.data, orig.scheme.length);
        orig_s.append("://");
        orig_s.append(orig.host.data, orig.host.length);
        if (gravity_url_has_port(uw->url) && orig.port > 0U) {
            orig_s.push_back(':');
            orig_s.append(std::to_string(orig.port));
        }
    }
    return JS_NewStringLen(ctx, orig_s.data(), orig_s.size());
}
JSValue js_url_get_search_params(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* vm = vm_from_ctx(ctx);
    auto* uw = static_cast<JsUrlWrap*>(JS_GetOpaque(tv, vm->url_class_id));
    if (uw == nullptr || uw->url == nullptr) return JS_UNDEFINED;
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
    if (argc < 1) return JS_FALSE;
    const std::string inp = js_to_std_string(ctx, argv[0]);
    GravityUrl* base_u = nullptr;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        const std::string bs = js_to_std_string(ctx, argv[1]);
        if (gravity_url_parse(bs.data(), bs.size(), nullptr, nullptr, &base_u) != GRAVITY_OK) {
            return JS_FALSE;
        }
    }
    const bool ok = gravity_url_can_parse(inp.data(), inp.size(), base_u);
    gravity_url_destroy(base_u);
    return JS_NewBool(ctx, ok);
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
    return obj;
}

JSValue js_params_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityUrlSearchParams* p = nullptr;
    if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
        p = gravity_url_search_params_create("", 0U, nullptr);
        if (p != nullptr) {
            if (JS_IsArray(argv[0])) {
                JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
                uint32_t len = 0U;
                (void)JS_ToUint32(ctx, &len, lv);
                JS_FreeValue(ctx, lv);
                for (uint32_t i = 0U; i < len; ++i) {
                    JSValue item = JS_GetPropertyUint32(ctx, argv[0], i);
                    if (JS_IsObject(item)) {
                        JSValue k = JS_GetPropertyUint32(ctx, item, 0U);
                        JSValue v = JS_GetPropertyUint32(ctx, item, 1U);
                        const std::string ks = js_to_std_string(ctx, k);
                        const std::string vs = js_to_std_string(ctx, v);
                        gravity_url_search_params_append(p, ks.data(), ks.size(), vs.data(), vs.size());
                        JS_FreeValue(ctx, k);
                        JS_FreeValue(ctx, v);
                    }
                    JS_FreeValue(ctx, item);
                }
            } else {
                JSPropertyEnum* ptab = nullptr;
                uint32_t plen = 0U;
                if (JS_GetOwnPropertyNames(
                        ctx, &ptab, &plen, argv[0], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                    for (uint32_t i = 0U; i < plen; ++i) {
                        const char* kn = JS_AtomToCString(ctx, ptab[i].atom);
                        JSValue v = JS_GetProperty(ctx, argv[0], ptab[i].atom);
                        if (kn != nullptr) {
                            const std::string vs = js_to_std_string(ctx, v);
                            gravity_url_search_params_append(p, kn, std::strlen(kn), vs.data(), vs.size());
                            JS_FreeCString(ctx, kn);
                        }
                        JS_FreeValue(ctx, v);
                        JS_FreeAtom(ctx, ptab[i].atom);
                    }
                    js_free(ctx, ptab);
                }
            }
        }
    } else {
        const std::string q = (argc >= 1 && !JS_IsUndefined(argv[0]))
                                  ? js_to_std_string(ctx, argv[0])
                                  : std::string{};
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
    JSValue url_ctor = JS_NewCFunction2(ctx, &js_url_ctor, "URL", 2, JS_CFUNC_constructor, 0);
    JS_SetPropertyStr(ctx, url_ctor, "canParse", JS_NewCFunction(ctx, &js_url_can_parse, "canParse", 2));
    JS_SetConstructor(ctx, url_ctor, url_proto);
    JS_SetPropertyStr(ctx, global, "URL", url_ctor);
    JS_FreeValue(ctx, url_proto);

    JSValue params_proto = JS_NewObject(ctx);
    JS_SetClassProto(ctx, vm->params_class_id, JS_DupValue(ctx, params_proto));
    JSValue params_ctor = JS_NewCFunction2(ctx, &js_params_ctor, "URLSearchParams", 1, JS_CFUNC_constructor, 0);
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

void install_svg_url_post_boot(QuickJsVmState*) {}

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

/* URLSearchParams iterator methods */
void append_svg_url_boot_usp_iter_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.URLSearchParams && globalThis.URLSearchParams.prototype) {\n"
        "    const usp = globalThis.URLSearchParams.prototype;\n"
        "    usp.entries = function*(){ const a = this._entries ? this._entries() : []; for (let i = 0; i < a.length; i++) yield a[i]; };\n"
        "    usp.keys = function*(){ const a = this._entries ? this._entries() : []; for (let i = 0; i < a.length; i++) yield a[i][0]; };\n"
        "    usp.values = function*(){ const a = this._entries ? this._entries() : []; for (let i = 0; i < a.length; i++) yield a[i][1]; };\n"
        "    usp[Symbol.iterator] = usp.entries;\n"
        "  }\n";
    out.append(kChunk);
}

/* SVGElement, SVGTransform, createSVG* factories */
void append_svg_url_boot_svg_core_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  globalThis.SVGElement = class SVGElement extends globalThis.Element {};\n"
        "  const _mkSvgXfObj = () => ({ type: 1, matrix: { a:1,b:0,c:0,d:1,e:0,f:0 }, _raw: '',\n"
        "    setTranslate(x,y){ this.type=2; this.matrix={a:1,b:0,c:0,d:1,e:+x||0,f:+y||0}; this._raw='translate('+(+x||0)+','+(+y||0)+')'; },\n"
        "    setScale(x,y){ this.type=3; this.matrix={a:+x||0,b:0,c:0,d:+y||0,e:0,f:0}; this._raw='scale('+(+x||0)+','+(+y||0)+')'; },\n"
        "    setRotate(a,cx=0,cy=0){ const r=(+a||0)*Math.PI/180; this.type=4; this.matrix={a:Math.cos(r),b:Math.sin(r),c:-Math.sin(r),d:Math.cos(r),e:0,f:0}; this._raw='rotate('+(+a||0)+' '+(+cx||0)+' '+(+cy||0)+')'; },\n"
        "    setMatrix(m){ this.type=1; this.matrix={a:+m.a,b:+m.b,c:+m.c,d:+m.d,e:+m.e,f:+m.f}; this._raw='matrix('+m.a+','+m.b+','+m.c+','+m.d+','+m.e+','+m.f+')'; }\n"
        "  });\n"
        "  const _mkSvgXfList = (el, attr) => {\n"
        "    const _parse = () => { const v = (el.getAttribute(attr)||'').trim(); return v ? (v.match(/[a-zA-Z]+\\s*\\([^)]*\\)/g) || []) : []; };\n"
        "    const list = {\n"
        "      get numberOfItems() { return _parse().length; },\n"
        "      get length() { return _parse().length; },\n"
        "      clear() { el.setAttribute(attr, ''); el.removeAttribute(attr); },\n"
        "      getItem(i) { const ps = _parse(); if (i < 0 || i >= ps.length) throw new DOMException('IndexSizeError','IndexSizeError'); const o = _mkSvgXfObj(); o._raw = ps[i]; return o; },\n"
        "      initialize(item) { el.setAttribute(attr, item && item._raw ? item._raw : ''); return item; },\n"
        "      appendItem(item) { const ps = _parse(); if (item && item._raw) ps.push(item._raw); el.setAttribute(attr, ps.join(' ')); return item; },\n"
        "      removeItem(i) { const ps = _parse(); if (i < 0 || i >= ps.length) throw new DOMException('IndexSizeError','IndexSizeError'); const r = ps.splice(i,1)[0]; el.setAttribute(attr, ps.join(' ')); const o = _mkSvgXfObj(); o._raw = r; return o; }\n"
        "    };\n"
        "    return { baseVal: list, animVal: list };\n"
        "  };\n"
        "  globalThis.SVGElement.prototype.createSVGTransform = function(){ return _mkSvgXfObj(); };\n"
        "  globalThis.SVGElement.prototype.createSVGRect = function(){ return { x: 0, y: 0, width: 0, height: 0 }; };\n"
        "  globalThis.SVGElement.prototype.createSVGPoint = function(){ return { x: 0, y: 0, matrixTransform(m){ return { x: (m&&m.a||1)*this.x + (m&&m.c||0)*this.y + (m&&m.e||0), y: (m&&m.b||0)*this.x + (m&&m.d||1)*this.y + (m&&m.f||0) }; } }; };\n"
        "  globalThis.SVGElement.prototype.createSVGMatrix = function(){ return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 }; };\n";
    out.append(kChunk);
}

/* SVGElement.prototype.getBBox and getTotalLength */
void append_svg_url_boot_svg_geom_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  globalThis.SVGElement.prototype.getBBox = function(){\n"
        "    const t = String(this.localName||'').toLowerCase();\n"
        "    const num = (a,d=0) => { const v = parseFloat(this.getAttribute(a)); return Number.isFinite(v) ? v : d; };\n"
        "    if (t==='rect') return { x: num('x'), y: num('y'), width: Math.max(0,num('width')), height: Math.max(0,num('height')) };\n"
        "    if (t==='circle') { const r = Math.max(0,num('r')); return { x: num('cx')-r, y: num('cy')-r, width: r*2, height: r*2 }; }\n"
        "    if (t==='ellipse') { const rx = Math.max(0,num('rx')), ry = Math.max(0,num('ry')); return { x: num('cx')-rx, y: num('cy')-ry, width: rx*2, height: ry*2 }; }\n"
        "    if (t==='text') {\n"
        "      const fs = parseFloat((this.style&&this.style.fontSize)||this.getAttribute('font-size')||'16') || 16;\n"
        "      const cps = Array.from(String(this.textContent||''));\n"
        "      const wm = String((this.style&&this.style.writingMode)||this.getAttribute('writing-mode')||'').toLowerCase();\n"
        "      const vert = (wm==='vertical-rl'||wm==='vertical-lr'||wm==='tb'||wm==='tb-rl');\n"
        "      const span = cps.length * fs;\n"
        "      return vert ? { x: num('x')-fs*0.5, y: num('y'), width: fs, height: span } : { x: num('x'), y: num('y')-fs*0.8, width: span, height: fs };\n"
        "    }\n"
        "    return { x: 0, y: 0, width: 0, height: 0 };\n"
        "  };\n"
        "  globalThis.SVGElement.prototype.getTotalLength = function(){\n"
        "    const t = String(this.localName||'').toLowerCase();\n"
        "    const num = (a,d=0) => { const v = parseFloat(this.getAttribute(a)); return Number.isFinite(v) ? v : d; };\n"
        "    if (t==='circle') return 2*Math.PI*Math.max(0,num('r'));\n"
        "    if (t==='rect') return 2*(Math.max(0,num('width'))+Math.max(0,num('height')));\n"
        "    if (t==='line') return Math.hypot(num('x2')-num('x1'), num('y2')-num('y1'));\n"
        "    return 0;\n"
        "  };\n";
    out.append(kChunk);
}

/* SVG transform lists, viewBox, SMIL timing API, currentScale */
void append_svg_url_boot_svg_smil_viewbox_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  ['gradientTransform','patternTransform','transform'].forEach(p => {\n"
        "    Object.defineProperty(globalThis.SVGElement.prototype, p, { get(){ return _mkSvgXfList(this, p); }, enumerable:true, configurable:true });\n"
        "  });\n"
        "  Object.defineProperty(globalThis.SVGElement.prototype, 'viewBox', { get(){\n"
        "    const el = this;\n"
        "    const rd = () => { const a = (el.getAttribute('viewBox')||'').trim().split(/[\\s,]+/).map(Number); return a.length===4 && a.every(Number.isFinite) ? a : [0,0,0,0]; };\n"
        "    const wr = (i, v) => { const a = rd(); a[i] = Number(v); el.setAttribute('viewBox', a.join(' ')); };\n"
        "    const rect = { get x(){ return rd()[0]; }, set x(v){ wr(0,v); }, get y(){ return rd()[1]; }, set y(v){ wr(1,v); }, get width(){ return rd()[2]; }, set width(v){ wr(2,v); }, get height(){ return rd()[3]; }, set height(v){ wr(3,v); } };\n"
        "    return { baseVal: rect, animVal: rect };\n"
        "  }, enumerable:true, configurable:true });\n"
        "  globalThis.SVGElement.prototype.setCurrentTime = function(sec){\n"
        "    const t = Number(sec); if (Number.isFinite(t)) this.setAttribute('data-gravity-smil-time', String(Math.max(0, t)));\n"
        "  };\n"
        "  globalThis.SVGElement.prototype.getCurrentTime = function(){\n"
        "    const v = parseFloat(this.getAttribute('data-gravity-smil-time') || '0'); return Number.isFinite(v) ? v : 0;\n"
        "  };\n"
        "  globalThis.SVGElement.prototype.pauseAnimations = function(){ this._gravitySmilPaused = true; };\n"
        "  globalThis.SVGElement.prototype.unpauseAnimations = function(){ this._gravitySmilPaused = false; };\n"
        "  globalThis.SVGElement.prototype.animationsPaused = function(){ return !!this._gravitySmilPaused; };\n"
        "  globalThis.SVGElement.prototype.beginElement = function(){\n"
        "    const svg = (this.ownerSVGElement || (this.closest && this.closest('svg')) || document.documentElement);\n"
        "    const cur = (svg && svg.getCurrentTime) ? svg.getCurrentTime() : 0;\n"
        "    this.setAttribute('begin', cur + 's');\n"
        "  };\n"
        "  globalThis.SVGElement.prototype.beginElementAt = function(off){\n"
        "    const svg = (this.ownerSVGElement || (this.closest && this.closest('svg')) || document.documentElement);\n"
        "    const cur = (svg && svg.getCurrentTime) ? svg.getCurrentTime() : 0;\n"
        "    this.setAttribute('begin', (cur + (Number(off)||0)) + 's');\n"
        "  };\n"
        "  globalThis.SVGElement.prototype.endElement = function(){ this.setAttribute('end', '0s'); };\n"
        "  Object.defineProperty(globalThis.SVGElement.prototype, 'currentScale', {\n"
        "    get(){ const v = Number(this._gravityCurrentScale); return Number.isFinite(v) && v > 0 ? v : 1; },\n"
        "    set(v){ const n = Number(v); if (Number.isFinite(n) && n > 0) { this._gravityCurrentScale = n; if (this === document.documentElement && String(this.localName||this.tagName||'').toLowerCase() === 'svg' && this.style) { this.style.transformOrigin = '0 0'; this.style.transform = 'scale(' + n + ')'; } } },\n"
        "    enumerable:true, configurable:true\n"
        "  });\n";
    out.append(kChunk);
}

/* HTMLAnchorElement/HTMLAreaElement URL decomposition properties */
void append_svg_url_boot_link_url_props_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  const _linkUrlProp = part => ({ get(){ try { const u = new URL(this.getAttribute('href')||'', globalThis._gravityCurHref?globalThis._gravityCurHref():'https://wpt.test/'); return u[part]||''; } catch(_) { return ''; } }, set(v){ try { const base = globalThis._gravityCurHref?globalThis._gravityCurHref():'https://wpt.test/'; const u = new URL(this.getAttribute('href')||base, base); const s = String(v); if(part==='pathname'){ const p = s.startsWith('/') ? s : ('/'+s); const n = new URL(u.protocol+'//'+u.host+p+u.search+u.hash); this.setAttribute('href', n.href); } else { u[part] = s; this.setAttribute('href', u.href); } } catch(_) {} }, configurable: true });\n"
        "  for (const ap of [globalThis.HTMLAnchorElement && globalThis.HTMLAnchorElement.prototype, globalThis.HTMLAreaElement && globalThis.HTMLAreaElement.prototype]) {\n"
        "    if (ap) for (const part of ['protocol','host','hostname','port','pathname','search','hash','origin']) Object.defineProperty(ap, part, _linkUrlProp(part));\n"
        "  }\n";
    out.append(kChunk);
}

} /* namespace gravity::qjs */
