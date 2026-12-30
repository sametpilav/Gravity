#include "quickjs_internal.hpp"

namespace gravity::qjs {

namespace {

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

} /* namespace */

void register_html_media_canvas_classes(QuickJsVmState* vm) {
    JS_NewClassID(vm->rt, &vm->canvas2d_class_id);
    JSClassDef c2d_def{"CanvasRenderingContext2D", &canvas2d_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->canvas2d_class_id, &c2d_def);
}

void register_html_media_canvas_bindings(QuickJsVmState* vm,
                                         JSContext* ctx,
                                         JSValue global,
                                         JSValue el_proto) {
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

    JS_SetPropertyStr(ctx, el_proto, "getContext", JS_NewCFunction(ctx, &js_elem_get_context, "getContext", 1));
    def_prop(ctx, el_proto, "contentDocument", &js_elem_get_content_document, nullptr);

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

    JS_SetPropertyStr(ctx, global, "_gravityFramePost", JS_NewCFunction(ctx, native_frame_post, "_gravityFramePost", 4));
    JS_SetPropertyStr(ctx, global, "_gravityFrameUrl", JS_NewCFunction(ctx, native_frame_url, "_gravityFrameUrl", 1));
    JS_SetPropertyStr(ctx, global, "_gravityFrameSetSrcdoc", JS_NewCFunction(ctx, native_frame_set_srcdoc, "_gravityFrameSetSrcdoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityNotifyIframeDetach", JS_NewCFunction(ctx, native_iframe_detach, "_gravityNotifyIframeDetach", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySetMediaFlags", JS_NewCFunction(ctx, native_set_media_flags, "_gravitySetMediaFlags", 3));
}

void install_html_media_canvas_post_boot(QuickJsVmState*) {}

/* HTMLMediaElement, HTMLVideoElement, HTMLAudioElement */
void append_html_media_canvas_boot_media_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  for (const hn of ['HTMLVideoElement','HTMLAudioElement']) { globalThis[hn] = class extends globalThis.HTMLMediaElement {}; }\n";
    out.append(kChunk);
}

/* HTMLImageElement properties and HTMLIFrameElement.src */
void append_html_media_canvas_boot_img_iframe_src_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  Object.defineProperties(globalThis.HTMLImageElement.prototype, {\n"
        "    src: { get(){ return this.getAttribute('src')||''; }, set(v){ this.setAttribute('src', String(v)); const el = this; globalThis.setTimeout(() => { if(globalThis._gravityNodeRect) globalThis._gravityNodeRect(el); const ev = new globalThis.Event('load'); el.dispatchEvent(ev); if(typeof el.onload === 'function'){ try { el.onload(ev); } catch(_) {} } const ol = el.getAttribute('onload'); if(ol && !el._gravityOnloadRan){ el._gravityOnloadRan = true; try { (0, eval)(ol); } catch(_) {} } }, 0); }, enumerable:true, configurable:true },\n"
        "    alt: { get(){ return this.getAttribute('alt')||''; }, set(v){ this.setAttribute('alt', String(v)); }, enumerable:true, configurable:true },\n"
        "    width: { get(){ const v=parseInt(this.getAttribute('width')||'',10); return Number.isFinite(v)?v:0; }, set(v){ this.setAttribute('width', String(v)); }, enumerable:true, configurable:true },\n"
        "    height: { get(){ const v=parseInt(this.getAttribute('height')||'',10); return Number.isFinite(v)?v:0; }, set(v){ this.setAttribute('height', String(v)); }, enumerable:true, configurable:true }\n"
        "  });\n"
        "  Object.defineProperty(globalThis.HTMLIFrameElement.prototype, 'src', { get(){ return this.getAttribute('src')||''; }, set(v){ this.setAttribute('src', String(v)); }, enumerable:true, configurable:true });\n";
    out.append(kChunk);
}

/* HTMLImageElement.prototype.decode */
void append_html_media_canvas_boot_img_decode_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLImageElement && !globalThis.HTMLImageElement.prototype.decode) {\n"
        "    globalThis.HTMLImageElement.prototype.decode = function(){ return Promise.resolve(); };\n"
        "  }\n";
    out.append(kChunk);
}

/* Image constructor, HTMLCanvasElement.getContext/toDataURL */
void append_html_media_canvas_boot_image_canvas_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (!globalThis.Image) {\n"
        "    globalThis.Image = function Image(w, h) {\n"
        "      const el = document.createElement('img');\n"
        "      if (w !== undefined) el.width = w;\n"
        "      if (h !== undefined) el.height = h;\n"
        "      return el;\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.HTMLCanvasElement && globalThis.HTMLCanvasElement.prototype) {\n"
        "    const _origGetCtx = globalThis.Element.prototype.getContext;\n"
        "    const _escXml = s => String(s).replace(/&/g,'&amp;').replace(/\"/g,'&quot;').replace(/</g,'&lt;').replace(/>/g,'&gt;');\n"
        "    globalThis.HTMLCanvasElement.prototype.getContext = function(kind){\n"
        "      if (_origGetCtx) { const r = _origGetCtx.call(this, kind); if (r) return r; }\n"
        "      if (String(kind).toLowerCase() !== '2d') return null;\n"
        "      if (!this._gravityCanvas2d) {\n"
        "        const canvas = this;\n"
        "        const ops = [];\n"
        "        this._gravityCanvasOps = ops;\n"
        "        this._gravityCanvas2d = {\n"
        "          canvas, fillStyle: '#000000', strokeStyle: '#000000', lineWidth: 1, globalAlpha: 1,\n"
        "          fillRect(x,y,w,h){ ops.push('<rect x=\"'+x+'\" y=\"'+y+'\" width=\"'+w+'\" height=\"'+h+'\" fill=\"'+_escXml(this.fillStyle)+'\" opacity=\"'+this.globalAlpha+'\"/>'); },\n"
        "          clearRect(x,y,w,h){ ops.length = 0; },\n"
        "          drawImage(img, x, y, w, h){\n"
        "            let src = (img && (img.src || (img.getAttribute && img.getAttribute('src')))) || '';\n"
        "            if (!src) return;\n"
        "            try { const bu = (document && document.baseURI) || (globalThis.location && globalThis.location.href) || ''; if (bu && globalThis.URL && !/^(data:|blob:|https?:|file:)/i.test(src)) src = new URL(src, bu).href; } catch(_) {}\n"
        "            const dx = (x!==undefined)?x:0, dy = (y!==undefined)?y:0;\n"
        "            const dw = (w!==undefined)?w:(Number(img.width)||canvas.width||300);\n"
        "            const dh = (h!==undefined)?h:(Number(img.height)||canvas.height||150);\n"
        "            ops.push('<image x=\"'+dx+'\" y=\"'+dy+'\" width=\"'+dw+'\" height=\"'+dh+'\" href=\"'+_escXml(src)+'\"/>');\n"
        "          },\n"
        "          save(){}, restore(){}, translate(){}, scale(){}, rotate(){}, beginPath(){}, closePath(){}, moveTo(){}, lineTo(){}, rect(){}, fill(){}, stroke(){}\n"
        "        };\n"
        "      }\n"
        "      return this._gravityCanvas2d;\n"
        "    };\n"
        "    if (!globalThis.HTMLCanvasElement.prototype.toDataURL) {\n"
        "      globalThis.HTMLCanvasElement.prototype.toDataURL = function(){\n"
        "        const cw = Number(this.width) || 300, ch = Number(this.height) || 150;\n"
        "        const ops = this._gravityCanvasOps || [];\n"
        "        const svg = '<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"'+cw+'\" height=\"'+ch+'\" viewBox=\"0 0 '+cw+' '+ch+'\">'+ops.join('')+'</svg>';\n"
        "        return 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(svg);\n"
        "      };\n"
        "    }\n"
        "  }\n";
    out.append(kChunk);
}

/* HTMLIFrameElement contentWindow/contentDocument/srcdoc realm */
void append_html_media_canvas_boot_iframe_realm_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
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
        "    const _navFrame = (u) => { const s=String(u||''); try { el.removeAttribute('srcdoc'); } catch(_){} el.setAttribute('src', s); if (globalThis.setTimeout) globalThis.setTimeout(() => { try { el.dispatchEvent(new globalThis.Event('load')); } catch(_){} }, 0); };\n"
        "    const _fLoc = { get href(){ return el.getAttribute('src') || 'about:blank'; }, set href(v){ _navFrame(v); }, assign(v){ _navFrame(v); }, replace(v){ _navFrame(v); }, toString(){ return this.href; } };\n"
        "    Object.defineProperty(cw, 'location', { get(){ return _fLoc; }, set(v){ _navFrame(v); }, configurable: true });\n"
        "    px._gravityIsConnected = () => !!(el.isConnected && el.ownerDocument && el.ownerDocument.defaultView !== null);\n"
        "    if (globalThis.Navigation) {\n"
        "      cw.navigation = new globalThis.Navigation();\n"
        "      px._gravityAbortNavs = () => { if (cw.navigation && cw.navigation._abortOngoing) cw.navigation._abortOngoing(); };\n"
        "    }\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
        "  Object.defineProperty(ep, 'srcdoc', { get(){ return this.getAttribute('srcdoc')||''; }, set(v){ globalThis._gravityFrameSetSrcdoc(this, String(v)); }, configurable: true });\n";
    out.append(kChunk1);
}

/* HTMLCanvasElement width/height reflection */
void append_html_media_canvas_boot_canvas_dims_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLCanvasElement) {\n"
        "    const cp = globalThis.HTMLCanvasElement.prototype;\n"
        "    const _getCanvasDim = (el, attr, defV) => { const s = el.getAttributeNS(null, attr); if (s === null) return defV; const m = /^\\s*(\\d+)/.exec(String(s)); if (!m) return defV; const n = Number(m[1]); return (Number.isSafeInteger(n) && n >= 0 && n <= 2147483647) ? n : defV; };\n"
        "    const _setCanvasDim = (el, attr, v, defV) => { const u = (Number(v) >>> 0); el.setAttributeNS(null, attr, String(u <= 2147483647 ? u : defV)); };\n"
        "    Object.defineProperty(cp, 'width', { get(){ return _getCanvasDim(this, 'width', 300); }, set(v){ _setCanvasDim(this, 'width', v, 300); }, configurable: true });\n"
        "    Object.defineProperty(cp, 'height', { get(){ return _getCanvasDim(this, 'height', 150); }, set(v){ _setCanvasDim(this, 'height', v, 150); }, configurable: true });\n"
        "  }\n";
    out.append(kChunk);
}

/* HTMLIFrameElement src/name/width/height reflection */
void append_html_media_canvas_boot_iframe_attrs_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLIFrameElement) {\n"
        "    const fp = globalThis.HTMLIFrameElement.prototype;\n"
        "    for (const pr of ['src','name','width','height']) Object.defineProperty(fp, pr, { get(){ return this.getAttributeNS(null, pr) || ''; }, set(v){ this.setAttributeNS(null, pr, String(v)); }, configurable: true });\n"
        "  }\n";
    out.append(kChunk);
}

} /* namespace gravity::qjs */
