#include "quickjs_internal.hpp"
#include <atomic>

namespace gravity::qjs {

namespace {
std::atomic<uint64_t> g_qjs_dom_cache_gen{1ULL};
} /* namespace */

void invalidate_dom_query_caches() noexcept {
    g_qjs_dom_cache_gen.fetch_add(1ULL, std::memory_order_acq_rel);
}

bool is_cdata_node(const QuickJsVmState* vm, const GravityDocument* doc, GravityNodeId node) noexcept {
    return vm != nullptr && doc != nullptr && node != GRAVITY_NODE_INVALID &&
           vm->cdata_nodes.contains(doc_node_key(doc, node));
}

bool is_detached_doc_xml(const QuickJsVmState* vm, const GravityDocument* doc) noexcept {
    return vm != nullptr && doc != nullptr && vm->xml_docs.contains(doc);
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

GravityNodeId resolve_doc_node(QuickJsVmState* vm,
                               JSValueConst val,
                               GravityDocument** out_doc,
                               std::shared_ptr<DetachedDocRc>* out_rc) noexcept {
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
                                  std::shared_ptr<DetachedDocRc>* out_rc) noexcept {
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

JSValue collect_by_class_js(JSContext* ctx,
                            GravityDocument* doc,
                            const std::shared_ptr<DetachedDocRc>& rc,
                            GravityNodeId root,
                            std::string_view class_names) {
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return arr;
    auto is_ascii_ws = [](char c) noexcept -> bool {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
    };
    const bool quirks = (gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
    std::vector<std::string> want;
    size_t p = 0U;
    while (p < class_names.size()) {
        while (p < class_names.size() && is_ascii_ws(class_names[p])) ++p;
        if (p >= class_names.size()) break;
        const size_t s = p;
        while (p < class_names.size() && !is_ascii_ws(class_names[p])) ++p;
        std::string tok(class_names.substr(s, p - s));
        if (quirks) {
            for (char& ch : tok) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
            }
        }
        want.push_back(std::move(tok));
    }
    if (want.empty()) return arr;

    auto class_token_eq = [quirks](std::string_view elem_tok, std::string_view w) noexcept -> bool {
        if (elem_tok.size() != w.size()) return false;
        if (!quirks) return elem_tok == w;
        for (size_t i = 0U; i < elem_tok.size(); ++i) {
            char c = elem_tok[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
            if (c != w[i]) return false;
        }
        return true;
    };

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
            GravityStrSpan cls_sp{};
            if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                cls_sp.data != nullptr && cls_sp.length > 0U) {
                const std::string_view csv(cls_sp.data, cls_sp.length);
                bool all_ok = true;
                for (const std::string& w : want) {
                    bool found = false;
                    size_t cp = 0U;
                    while (cp < csv.size()) {
                        while (cp < csv.size() && is_ascii_ws(csv[cp])) ++cp;
                        if (cp >= csv.size()) break;
                        const size_t cs = cp;
                        while (cp < csv.size() && !is_ascii_ws(csv[cp])) ++cp;
                        if (class_token_eq(csv.substr(cs, cp - cs), w)) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        all_ok = false;
                        break;
                    }
                }
                if (all_ok) {
                    JS_SetPropertyUint32(ctx, arr, out_i++, make_doc_node_js(ctx, doc, rc, nid));
                }
            }
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    return arr;
}

/* Thread-local RAII parsed selector LRU cache & per-doc ID lookup table (0 leaks on exit). */
struct QuickJsSelectorCache {
    static constexpr size_t kMaxEntries = 64U;
    struct Entry {
        std::string text;
        GravityCssSelectorList* list = nullptr;
        uint64_t stamp = 0ULL;
    };
    std::vector<Entry> entries;
    uint64_t clock = 0ULL;

    ~QuickJsSelectorCache() {
        for (Entry& e : entries) {
            if (e.list != nullptr) gravity_css_selector_destroy(e.list);
        }
    }

    const GravityCssSelectorList* get_or_parse(std::string_view sel_str) {
        for (Entry& e : entries) {
            if (e.text == sel_str) {
                e.stamp = ++clock;
                return e.list;
            }
        }
        GravityCssSelectorList* parsed = nullptr;
        if (gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &parsed) !=
                GRAVITY_OK ||
            parsed == nullptr) {
            return nullptr;
        }
        if (entries.size() < kMaxEntries) {
            entries.push_back(Entry{std::string(sel_str), parsed, ++clock});
            return parsed;
        }
        size_t victim = 0U;
        for (size_t i = 1U; i < entries.size(); ++i) {
            if (entries[i].stamp < entries[victim].stamp) victim = i;
        }
        if (entries[victim].list != nullptr) gravity_css_selector_destroy(entries[victim].list);
        entries[victim] = Entry{std::string(sel_str), parsed, ++clock};
        return parsed;
    }
};

thread_local QuickJsSelectorCache g_qjs_selector_cache;

struct QuickJsDocIdCache {
    static constexpr size_t kMinNodesToIndex = 64U;
    uint64_t gen = 0ULL;
    uint64_t doc_uid = 0ULL;
    const GravityDocument* doc = nullptr;
    uint64_t version = 0ULL;
    std::unordered_map<std::string, GravityNodeId> id_map;
    std::unordered_set<std::string> dup_ids;

    void ensure_built(const GravityDocument* target_doc, uint64_t target_uid) {
        const uint64_t cur_gen = g_qjs_dom_cache_gen.load(std::memory_order_acquire);
        const uint64_t ver = gravity_dom_style_epoch(target_doc);
        if (gen == cur_gen && doc_uid == target_uid && doc == target_doc && version == ver) return;
        gen = cur_gen;
        doc_uid = target_uid;
        doc = target_doc;
        version = ver;
        id_map.clear();
        dup_ids.clear();
        const GravityNodeId doc_root = gravity_document_root(target_doc);
        std::vector<GravityNodeId> stk{doc_root};
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (nid != doc_root && gravity_dom_node_kind(target_doc, nid) == GRAVITY_NODE_ELEMENT) {
                GravityStrSpan idsp{};
                if (gravity_dom_element_get_attr(target_doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                    idsp.data != nullptr && idsp.length > 0U) {
                    std::string id_s(idsp.data, idsp.length);
                    if (!id_map.try_emplace(id_s, nid).second) {
                        dup_ids.insert(std::move(id_s));
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_last_child(target_doc, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(target_doc, ch)) {
                stk.push_back(ch);
            }
        }
    }

    GravityNodeId find_in_document(const GravityDocument* target_doc,
                                   uint64_t target_uid,
                                   std::string_view target_id) {
        if (target_doc == nullptr || target_id.empty()) return GRAVITY_NODE_INVALID;
        const size_t n_nodes = gravity_document_node_count(target_doc);
        const GravityNodeId doc_root = gravity_document_root(target_doc);
        if (n_nodes <= kMinNodesToIndex) {
            std::vector<GravityNodeId> stk{doc_root};
            while (!stk.empty()) {
                const GravityNodeId nid = stk.back();
                stk.pop_back();
                if (nid != doc_root && gravity_dom_node_kind(target_doc, nid) == GRAVITY_NODE_ELEMENT) {
                    GravityStrSpan idsp{};
                    if (gravity_dom_element_get_attr(target_doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                        std::string_view(idsp.data, idsp.length) == target_id) {
                        return nid;
                    }
                }
                for (GravityNodeId ch = gravity_dom_node_last_child(target_doc, nid);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_prev_sibling(target_doc, ch)) {
                    stk.push_back(ch);
                }
            }
            return GRAVITY_NODE_INVALID;
        }
        ensure_built(target_doc, target_uid);
        const auto it = id_map.find(std::string(target_id));
        return (it != id_map.end()) ? it->second : GRAVITY_NODE_INVALID;
    }

    bool lookup_unique_large(const GravityDocument* target_doc,
                             uint64_t target_uid,
                             std::string_view target_id,
                             GravityNodeId& out_node) {
        out_node = GRAVITY_NODE_INVALID;
        if (target_doc == nullptr || target_id.empty() ||
            gravity_document_node_count(target_doc) <= kMinNodesToIndex) {
            return false;
        }
        ensure_built(target_doc, target_uid);
        const std::string key(target_id);
        if (dup_ids.contains(key)) return false;
        const auto it = id_map.find(key);
        out_node = (it != id_map.end()) ? it->second : GRAVITY_NODE_INVALID;
        return true;
    }
};

struct QuickJsQsaResultCache {
    static constexpr size_t kMaxEntries = 32U;
    static constexpr size_t kMinNodesToCache = 128U;
    struct Entry {
        uint64_t gen = 0ULL;
        uint64_t doc_uid = 0ULL;
        const GravityDocument* doc = nullptr;
        uint64_t version = 0ULL;
        GravityNodeId root = GRAVITY_NODE_INVALID;
        std::string sel;
        std::vector<GravityNodeId> nodes;
        uint64_t stamp = 0ULL;
    };
    std::vector<Entry> entries;
    uint64_t clock = 0ULL;

    const std::vector<GravityNodeId>* find(uint64_t doc_uid,
                                           const GravityDocument* doc,
                                           uint64_t ver,
                                           GravityNodeId root,
                                           std::string_view sel) {
        const uint64_t cur_gen = g_qjs_dom_cache_gen.load(std::memory_order_acquire);
        for (Entry& e : entries) {
            if (e.gen == cur_gen && e.doc_uid == doc_uid && e.doc == doc && e.version == ver &&
                e.root == root && e.sel == sel) {
                e.stamp = ++clock;
                return &e.nodes;
            }
        }
        return nullptr;
    }

    void put(uint64_t doc_uid,
             const GravityDocument* doc,
             uint64_t ver,
             GravityNodeId root,
             std::string_view sel,
             std::vector<GravityNodeId> nodes) {
        const uint64_t cur_gen = g_qjs_dom_cache_gen.load(std::memory_order_acquire);
        if (entries.size() < kMaxEntries) {
            entries.push_back(Entry{cur_gen, doc_uid, doc, ver, root, std::string(sel), std::move(nodes), ++clock});
            return;
        }
        size_t victim = 0U;
        for (size_t i = 1U; i < entries.size(); ++i) {
            if (entries[i].stamp < entries[victim].stamp) victim = i;
        }
        entries[victim] = Entry{cur_gen, doc_uid, doc, ver, root, std::string(sel), std::move(nodes), ++clock};
    }
};

thread_local QuickJsQsaResultCache g_qjs_qsa_cache;

bool is_simple_ascii_tag_ident(std::string_view sv) noexcept {
    if (sv.empty()) return false;
    const unsigned char c0 = static_cast<unsigned char>(sv[0]);
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z'))) return false;
    for (size_t i = 1U; i < sv.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

bool parse_simple_tag_list_selector(std::string_view trimmed,
                                    std::vector<std::string>& out_raw_tags,
                                    std::vector<std::string>& out_lower_tags) {
    out_raw_tags.clear();
    out_lower_tags.clear();
    if (trimmed.empty()) return false;
    constexpr size_t kMaxFastTagListItems = 16U;
    size_t p = 0U;
    while (p <= trimmed.size()) {
        const size_t comma = trimmed.find(',', p);
        std::string_view part =
            (comma == std::string_view::npos) ? trimmed.substr(p) : trimmed.substr(p, comma - p);
        while (!part.empty() && (part.front() == ' ' || part.front() == '\t' ||
                                 part.front() == '\n' || part.front() == '\r' || part.front() == '\f')) {
            part.remove_prefix(1U);
        }
        while (!part.empty() && (part.back() == ' ' || part.back() == '\t' ||
                                 part.back() == '\n' || part.back() == '\r' || part.back() == '\f')) {
            part.remove_suffix(1U);
        }
        if (!is_simple_ascii_tag_ident(part) || out_raw_tags.size() >= kMaxFastTagListItems) {
            return false;
        }
        std::string low(part);
        for (char& ch : low) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        }
        out_raw_tags.emplace_back(part);
        out_lower_tags.push_back(std::move(low));
        if (comma == std::string_view::npos) break;
        p = comma + 1U;
    }
    return !out_raw_tags.empty();
}

bool is_simple_ascii_ident_selector(std::string_view sv) noexcept {
    if (sv.empty()) return false;
    const unsigned char c0 = static_cast<unsigned char>(sv[0]);
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || c0 == '_' || c0 == '-')) {
        return false;
    }
    /* CSS Syntax 3 §4.3.10: bare "-" and "-<digit>" are NOT valid CSS identifiers. */
    constexpr size_t kMinNegIdentLen = 2U;
    if (c0 == '-' && (sv.size() < kMinNegIdentLen || (sv[1] >= '0' && sv[1] <= '9'))) {
        return false;
    }
    for (size_t i = 1U; i < sv.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool parse_simple_attr_presence_selector(std::string_view trimmed,
                                         std::string& out_raw_attr,
                                         std::string& out_lower_attr) {
    out_raw_attr.clear();
    out_lower_attr.clear();
    constexpr size_t kMinBracketAttrLen = 3U;
    constexpr size_t kBracketOverhead = 2U;
    if (trimmed.size() < kMinBracketAttrLen || trimmed.front() != '[' || trimmed.back() != ']') {
        return false;
    }
    std::string_view inner = trimmed.substr(1U, trimmed.size() - kBracketOverhead);
    while (!inner.empty() && (inner.front() == ' ' || inner.front() == '\t' ||
                              inner.front() == '\n' || inner.front() == '\r' || inner.front() == '\f')) {
        inner.remove_prefix(1U);
    }
    while (!inner.empty() && (inner.back() == ' ' || inner.back() == '\t' ||
                              inner.back() == '\n' || inner.back() == '\r' || inner.back() == '\f')) {
        inner.remove_suffix(1U);
    }
    if (!is_simple_ascii_ident_selector(inner)) return false;
    out_raw_attr.assign(inner);
    out_lower_attr = out_raw_attr;
    for (char& ch : out_lower_attr) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    return true;
}

bool extract_leading_descendant_id(std::string_view trimmed, std::string_view& out_id) noexcept {
    constexpr size_t kMinLeadingIdDescLen = 4U;
    if (trimmed.size() < kMinLeadingIdDescLen || trimmed[0] != '#') return false;
    if (trimmed.find(',') != std::string_view::npos) return false;
    constexpr std::string_view kScopePseudo = ":scope";
    if (trimmed.size() >= kScopePseudo.size()) {
        for (size_t sp = 0U; sp + kScopePseudo.size() <= trimmed.size(); ++sp) {
            if (trimmed[sp] == ':') {
                bool eq = true;
                for (size_t k = 1U; k < kScopePseudo.size(); ++k) {
                    char c = trimmed[sp + k];
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
                    if (c != kScopePseudo[k]) { eq = false; break; }
                }
                if (eq) return false;
            }
        }
    }
    size_t i = 1U;
    while (i < trimmed.size()) {
        const unsigned char c = static_cast<unsigned char>(trimmed[i]);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            ++i;
            continue;
        }
        break;
    }
    if (i <= 1U || i >= trimmed.size()) return false;
    const char sep = trimmed[i];
    if (sep != ' ' && sep != '\t' && sep != '\n' && sep != '\r' && sep != '\f' && sep != '>') {
        return false;
    }
    size_t j = i;
    while (j < trimmed.size() && (trimmed[j] == ' ' || trimmed[j] == '\t' ||
                                  trimmed[j] == '\n' || trimmed[j] == '\r' || trimmed[j] == '\f')) {
        ++j;
    }
    if (j >= trimmed.size() || trimmed[j] == '+' || trimmed[j] == '~') return false;
    const std::string_view cand_id = trimmed.substr(1U, i - 1U);
    if (!is_simple_ascii_ident_selector(cand_id)) return false;
    out_id = cand_id;
    return true;
}

thread_local QuickJsDocIdCache g_qjs_doc_id_cache;

std::string_view trim_sel_ws(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n' || s.front() == '\f')) {
        s.remove_prefix(1U);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n' || s.back() == '\f')) {
        s.remove_suffix(1U);
    }
    return s;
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
    if (!has_live_ev) JS_SetPropertyStr(ctx, ev_obj, "_dispatching", JS_TRUE);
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
    if (!has_live_ev) JS_SetPropertyStr(ctx, ev_obj, "_dispatching", JS_FALSE);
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
                bool may_tr = false;
                GravityStrSpan st_sp{};
                if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &st_sp) &&
                    st_sp.data != nullptr && st_sp.length > 0U &&
                    std::string_view(st_sp.data, st_sp.length).find("transition") != std::string_view::npos) {
                    may_tr = true;
                } else if (vm->host.node_may_have_transition == nullptr ||
                           vm->host.node_may_have_transition(doc, node, vm->host.host_ctx)) {
                    may_tr = true;
                }
                if (may_tr) {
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
        /* WHATWG HTML §13.2.5 / DOM Parsing outerHTML setter: script elements created by the
         * HTML fragment parsing algorithm have their already-started flag set and must not execute
         * when inserted into the document. Record creation realm and mark scripts iteratively. */
        if (!inserted.empty()) {
            const uint64_t drid = (vm != nullptr) ? doc_realm_id(vm, doc) : 0ULL;
            std::vector<GravityNodeId> pstk;
            pstk.reserve(inserted.size());
            for (size_t i = inserted.size(); i > 0U; --i) {
                pstk.push_back(inserted[i - 1U]);
            }
            while (!pstk.empty()) {
                const GravityNodeId cn = pstk.back();
                pstk.pop_back();
                if (vm != nullptr) {
                    vm->node_creation_realm_id[doc_node_key(doc, cn)] = drid;
                }
                if (gravity_dom_node_kind(doc, cn) == GRAVITY_NODE_ELEMENT &&
                    gravity_dom_node_namespace(doc, cn) == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(doc, cn) == GRAVITY_ATOM_SCRIPT) {
                    gravity_dom_mark_script_started(doc, cn);
                    if (vm != nullptr) {
                        vm->started_scripts.insert(doc_node_key(doc, cn));
                    }
                }
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    pstk.push_back(ch);
                }
            }
        }
        (void)gravity_dom_replace_child(doc, parent, tmp, node);
        gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
        if (vm != nullptr && !rc && is_node_connected_doc(doc, parent)) {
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
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    return JS_NULL;
}

struct SubjectPrefilter {
    bool has_tag = false;
    std::string tag_low;
    GravityAtom tag_atom = GRAVITY_ATOM_INVALID;
    bool has_id = false;
    std::string id_val;
    std::vector<std::string> classes;
    std::vector<std::string> attrs_low;
    std::vector<GravityAtom> attr_atoms_low;
};

static bool is_qsa_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static bool is_qsa_ident_start(char c) noexcept {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u == '-';
}

static bool is_qsa_ident_char(char c) noexcept {
    const unsigned char u = static_cast<unsigned char>(c);
    return is_qsa_ident_start(c) || (u >= '0' && u <= '9');
}

static std::string qsa_ascii_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c + ('a' - 'A')));
        else out.push_back(c);
    }
    return out;
}

static bool qsa_class_list_contains(std::string_view cls_attr,
                                    std::string_view target,
                                    bool case_insensitive) noexcept {
    size_t p = 0U;
    while (p < cls_attr.size()) {
        while (p < cls_attr.size() && is_qsa_ws(cls_attr[p])) ++p;
        const size_t s = p;
        while (p < cls_attr.size() && !is_qsa_ws(cls_attr[p])) ++p;
        if (p - s == target.size()) {
            const std::string_view tok = cls_attr.substr(s, p - s);
            if (!case_insensitive) {
                if (tok == target) return true;
            } else if (gravity_str_eq_ascii_ci(GravityStrSpan{tok.data(), tok.size()},
                                               GravityStrSpan{target.data(), target.size()})) {
                return true;
            }
        }
    }
    return false;
}

static bool extract_selector_subject_prefilters(std::string_view sel_sv,
                                                std::vector<SubjectPrefilter>& out_branches) {
    out_branches.clear();
    if (sel_sv.empty()) return false;
    for (size_t i = 0U; i < sel_sv.size(); ++i) {
        if (sel_sv[i] == '\\' || sel_sv[i] == '|') return false;
        if (sel_sv[i] == ':' && i + 1U < sel_sv.size() && sel_sv[i + 1U] == ':') return false;
    }

    std::vector<std::string_view> raw_branches;
    {
        int paren = 0;
        int bracket = 0;
        char quote = '\0';
        size_t start = 0U;
        for (size_t i = 0U; i < sel_sv.size(); ++i) {
            const char c = sel_sv[i];
            if (quote != '\0') {
                if (c == quote) quote = '\0';
                continue;
            }
            if (c == '"' || c == '\'') { quote = c; continue; }
            if (c == '(') { ++paren; continue; }
            if (c == ')') { if (--paren < 0) return false; continue; }
            if (c == '[') { ++bracket; continue; }
            if (c == ']') { if (--bracket < 0) return false; continue; }
            if (c == ',' && paren == 0 && bracket == 0) {
                raw_branches.push_back(sel_sv.substr(start, i - start));
                start = i + 1U;
            }
        }
        if (paren != 0 || bracket != 0 || quote != '\0') return false;
        raw_branches.push_back(sel_sv.substr(start));
    }

    out_branches.reserve(raw_branches.size());
    for (std::string_view br : raw_branches) {
        br = trim_sel_ws(br);
        if (br.empty()) return false;

        int paren = 0;
        int bracket = 0;
        char quote = '\0';
        size_t last_comb_end = 0U;
        for (size_t i = 0U; i < br.size(); ++i) {
            const char c = br[i];
            if (quote != '\0') {
                if (c == quote) quote = '\0';
                continue;
            }
            if (c == '"' || c == '\'') { quote = c; continue; }
            if (c == '(') { ++paren; continue; }
            if (c == ')') { --paren; continue; }
            if (c == '[') { ++bracket; continue; }
            if (c == ']') { --bracket; continue; }
            if (paren == 0 && bracket == 0 &&
                (is_qsa_ws(c) || c == '>' || c == '+' || c == '~')) {
                last_comb_end = i + 1U;
            }
        }
        const std::string_view subj = br.substr(last_comb_end);
        if (subj.empty()) return false;

        SubjectPrefilter pf{};
        size_t p = 0U;
        if (subj[p] == '*') {
            ++p;
        } else if (is_qsa_ident_start(subj[p])) {
            const size_t s = p;
            while (p < subj.size() && is_qsa_ident_char(subj[p])) ++p;
            pf.has_tag = true;
            pf.tag_low = qsa_ascii_lower(subj.substr(s, p - s));
        }
        while (p < subj.size()) {
            const char c = subj[p];
            if (c == '#') {
                ++p;
                const size_t s = p;
                while (p < subj.size() && is_qsa_ident_char(subj[p])) ++p;
                if (p == s) return false;
                pf.has_id = true;
                pf.id_val.assign(subj.data() + s, p - s);
            } else if (c == '.') {
                ++p;
                const size_t s = p;
                while (p < subj.size() && is_qsa_ident_char(subj[p])) ++p;
                if (p == s) return false;
                pf.classes.emplace_back(subj.data() + s, p - s);
            } else if (c == '[') {
                ++p;
                while (p < subj.size() && is_qsa_ws(subj[p])) ++p;
                const size_t s = p;
                while (p < subj.size() && is_qsa_ident_char(subj[p])) ++p;
                if (p == s) return false;
                const std::string_view aname = subj.substr(s, p - s);
                pf.attrs_low.push_back(qsa_ascii_lower(aname));
                char aq = '\0';
                while (p < subj.size()) {
                    const char ac = subj[p++];
                    if (aq != '\0') {
                        if (ac == aq) aq = '\0';
                    } else if (ac == '"' || ac == '\'') {
                        aq = ac;
                    } else if (ac == ']') {
                        break;
                    }
                }
                if (aq != '\0') return false;
            } else if (c == ':') {
                ++p;
                while (p < subj.size() && is_qsa_ident_char(subj[p])) ++p;
                if (p < subj.size() && subj[p] == '(') {
                    int pd = 0;
                    char pq = '\0';
                    while (p < subj.size()) {
                        const char pc = subj[p++];
                        if (pq != '\0') {
                            if (pc == pq) pq = '\0';
                        } else if (pc == '"' || pc == '\'') {
                            pq = pc;
                        } else if (pc == '(') {
                            ++pd;
                        } else if (pc == ')') {
                            if (--pd == 0) break;
                        }
                    }
                    if (pd != 0 || pq != '\0') return false;
                }
            } else {
                return false;
            }
        }
        if (!pf.has_tag && !pf.has_id && pf.classes.empty() && pf.attrs_low.empty()) {
            return false;
        }
        out_branches.push_back(std::move(pf));
    }
    return !out_branches.empty();
}

static bool query_prefiltered_nodes(const GravityDocument* doc,
                                    GravityNodeId eff_root,
                                    GravityNodeId query_root,
                                    std::string_view trimmed,
                                    const GravityCssSelectorList* sel,
                                    bool stop_first,
                                    std::vector<GravityNodeId>& out_nodes) {
    out_nodes.clear();
    if (doc == nullptr || sel == nullptr || eff_root == GRAVITY_NODE_INVALID) return false;
    const GravityNodeId tree_root = gravity_dom_tree_root(doc, eff_root);
    if (tree_root != GRAVITY_NODE_INVALID &&
        gravity_dom_node_kind(doc, tree_root) == GRAVITY_NODE_SHADOW_ROOT) {
        return false;
    }
    const GravityNodeId doc_root = gravity_document_root(doc);
    const GravityNodeId scope_root =
        (gravity_dom_node_kind(doc, eff_root) == GRAVITY_NODE_ELEMENT) ? eff_root : GRAVITY_NODE_INVALID;
    if (trimmed == ":scope") {
        if (eff_root == doc_root) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, doc_root);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
                    gravity_css_selector_matches_scoped(sel, doc, ch, scope_root)) {
                    out_nodes.push_back(ch);
                    if (stop_first) break;
                }
            }
        }
        return true;
    }

    std::vector<SubjectPrefilter> branches;
    if (!extract_selector_subject_prefilters(trimmed, branches)) return false;

    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    for (SubjectPrefilter& b : branches) {
        if (b.has_tag && atoms != nullptr) {
            b.tag_atom = gravity_atom_lookup(atoms, b.tag_low.data(), b.tag_low.size());
        }
        b.attr_atoms_low.reserve(b.attrs_low.size());
        for (const std::string& al : b.attrs_low) {
            b.attr_atoms_low.push_back(
                atoms != nullptr ? gravity_atom_lookup(atoms, al.data(), al.size()) : GRAVITY_ATOM_INVALID);
        }
    }

    const bool quirks = (gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
    const GravityNodeId walk_root = (query_root == GRAVITY_NODE_INVALID) ? eff_root : query_root;
    std::vector<GravityNodeId> stk;
    for (GravityNodeId ch = gravity_dom_node_last_child(doc, walk_root);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_prev_sibling(doc, ch)) {
        stk.push_back(ch);
    }
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityNamespace ns = gravity_dom_node_namespace(doc, nid);
            const GravityAtom ln = gravity_dom_node_local_name(doc, nid);
            bool cls_fetched = false;
            bool has_cls = false;
            GravityStrSpan cls_sp{};
            bool id_fetched = false;
            bool has_id = false;
            GravityStrSpan id_sp{};

            bool candidate = false;
            for (const SubjectPrefilter& b : branches) {
                if (b.has_tag) {
                    if (ns == GRAVITY_NS_HTML && b.tag_atom != GRAVITY_ATOM_INVALID) {
                        if (ln != b.tag_atom) continue;
                    } else {
                        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, nid);
                        if (tsp.data == nullptr ||
                            !gravity_str_eq_ascii_ci(
                                tsp, GravityStrSpan{b.tag_low.data(), b.tag_low.size()})) {
                            continue;
                        }
                    }
                }
                if (b.has_id) {
                    if (!id_fetched) {
                        id_fetched = true;
                        has_id = gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                                 id_sp.data != nullptr;
                    }
                    if (!has_id) continue;
                    const std::string_view isv(id_sp.data, id_sp.length);
                    if (!quirks) {
                        if (isv != b.id_val) continue;
                    } else if (!gravity_str_eq_ascii_ci(
                                   id_sp, GravityStrSpan{b.id_val.data(), b.id_val.size()})) {
                        continue;
                    }
                }
                if (!b.classes.empty()) {
                    if (!cls_fetched) {
                        cls_fetched = true;
                        has_cls = gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                                  cls_sp.data != nullptr && cls_sp.length > 0U;
                    }
                    if (!has_cls) continue;
                    const std::string_view csv(cls_sp.data, cls_sp.length);
                    bool all_cls = true;
                    for (const std::string& cl : b.classes) {
                        if (!qsa_class_list_contains(csv, cl, quirks)) {
                            all_cls = false;
                            break;
                        }
                    }
                    if (!all_cls) continue;
                }
                if (!b.attrs_low.empty()) {
                    bool all_attrs = true;
                    for (size_t ai = 0U; ai < b.attrs_low.size(); ++ai) {
                        bool ok_a = false;
                        if (ns == GRAVITY_NS_HTML && b.attr_atoms_low[ai] != GRAVITY_ATOM_INVALID) {
                            ok_a = gravity_dom_element_has_attr(doc, nid, b.attr_atoms_low[ai]);
                        } else {
                            const size_t ac = gravity_dom_element_attr_count(doc, nid);
                            for (size_t k = 0U; k < ac; ++k) {
                                GravityAttrView av{};
                                if (gravity_dom_element_attr_at(doc, nid, k, &av) &&
                                    av.ns == GRAVITY_NS_NONE &&
                                    gravity_str_eq_ascii_ci(
                                        av.name_str,
                                        GravityStrSpan{b.attrs_low[ai].data(), b.attrs_low[ai].size()})) {
                                    ok_a = true;
                                    break;
                                }
                            }
                        }
                        if (!ok_a) { all_attrs = false; break; }
                    }
                    if (!all_attrs) continue;
                }
                candidate = true;
                break;
            }
            if (candidate && gravity_css_selector_matches_scoped(sel, doc, nid, scope_root)) {
                out_nodes.push_back(nid);
                if (stop_first) break;
            }
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    return true;
}

JSValue js_elem_query_selector(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string sel_str = js_to_std_string(ctx, argv[0]);
    const std::string_view trimmed = trim_sel_ws(sel_str);
    const bool is_quirks = (gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
    constexpr size_t kMinPrefixSelLen = 2U;
    const uint64_t doc_uid = (rc != nullptr) ? rc->cache_id : 0ULL;
    if (!is_quirks && trimmed.size() >= kMinPrefixSelLen && trimmed[0] == '#' &&
        is_simple_ascii_ident_selector(trimmed.substr(1U))) {
        const std::string_view want_id = trimmed.substr(1U);
        const GravityNodeId doc_root = gravity_document_root(doc);
        if (root == doc_root) {
            return make_doc_node_js(ctx, doc, rc, g_qjs_doc_id_cache.find_in_document(doc, doc_uid, want_id));
        }
        std::vector<GravityNodeId> stk;
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, root);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                GravityStrSpan idsp{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                    std::string_view(idsp.data, idsp.length) == want_id) {
                    return make_doc_node_js(ctx, doc, rc, nid);
                }
            }
            for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(doc, ch)) {
                stk.push_back(ch);
            }
        }
        return JS_NULL;
    }
    const GravityCssSelectorList* sel = g_qjs_selector_cache.get_or_parse(sel_str);
    if (sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    std::vector<GravityNodeId> fast_one;
    if (query_prefiltered_nodes(doc, root, root, trimmed, sel, true, fast_one)) {
        return make_doc_node_js(ctx, doc, rc, fast_one.empty() ? GRAVITY_NODE_INVALID : fast_one.front());
    }
    const GravityNodeId match = gravity_css_query_selector(sel, doc, root);
    return make_doc_node_js(ctx, doc, rc, match);
}

JSValue query_all_to_js_array(JSContext* ctx,
                              const GravityDocument* doc,
                              const std::shared_ptr<DetachedDocRc>& rc,
                              GravityNodeId root,
                              const std::string& sel_str) {
    if (doc == nullptr) return JS_NewArray(ctx);
    const std::string_view trimmed = trim_sel_ws(sel_str);
    const GravityNodeId doc_root = gravity_document_root(doc);
    const GravityNodeId eff_root = (root == GRAVITY_NODE_INVALID) ? doc_root : root;
    const uint64_t doc_uid = (rc != nullptr) ? rc->cache_id : 0ULL;
    const bool is_quirks = (gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
    const bool cacheable =
        (gravity_document_node_count(doc) >= QuickJsQsaResultCache::kMinNodesToCache &&
         trimmed.find(':') == std::string_view::npos);
    const uint64_t cur_ver = cacheable ? gravity_dom_style_epoch(doc) : 0ULL;
    if (cacheable) {
        if (const std::vector<GravityNodeId>* cached =
                g_qjs_qsa_cache.find(doc_uid, doc, cur_ver, eff_root, trimmed)) {
            JSValue arr = JS_NewArray(ctx);
            for (size_t i = 0U; i < cached->size(); ++i) {
                JS_SetPropertyUint32(
                    ctx, arr, static_cast<uint32_t>(i),
                    make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, (*cached)[i]));
            }
            return arr;
        }
    }
    constexpr size_t kMinPrefixSelLen = 2U;
    if (!is_quirks && trimmed.size() >= kMinPrefixSelLen && trimmed[0] == '.' &&
        is_simple_ascii_ident_selector(trimmed.substr(1U))) {
        return collect_by_class_js(ctx, const_cast<GravityDocument*>(doc), rc, eff_root,
                                   trimmed.substr(1U));
    }
    if (!is_quirks && trimmed.size() >= kMinPrefixSelLen && trimmed[0] == '#' &&
        is_simple_ascii_ident_selector(trimmed.substr(1U))) {
        const std::string_view want_id = trimmed.substr(1U);
        GravityNodeId uniq_id_node = GRAVITY_NODE_INVALID;
        if (eff_root == doc_root &&
            g_qjs_doc_id_cache.lookup_unique_large(doc, doc_uid, want_id, uniq_id_node)) {
            JSValue arr = JS_NewArray(ctx);
            if (uniq_id_node != GRAVITY_NODE_INVALID) {
                JS_SetPropertyUint32(
                    ctx, arr, 0U,
                    make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, uniq_id_node));
            }
            return arr;
        }
        JSValue arr = JS_NewArray(ctx);
        uint32_t out_i = 0U;
        std::vector<GravityNodeId> stk;
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, eff_root);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                GravityStrSpan idsp{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                    std::string_view(idsp.data, idsp.length) == want_id) {
                    JS_SetPropertyUint32(
                        ctx, arr, out_i++,
                        make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, nid));
                }
            }
            for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(doc, ch)) {
                stk.push_back(ch);
            }
        }
        return arr;
    }

    /* Fast native DFS for single/comma-separated ASCII tag lists (e.g. `input`, `button,fieldset,...`). */
    {
        std::vector<std::string> raw_tags;
        std::vector<std::string> low_tags;
        if (parse_simple_tag_list_selector(trimmed, raw_tags, low_tags)) {
            const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
            std::vector<GravityAtom> low_atoms;
            low_atoms.reserve(low_tags.size());
            for (const std::string& lt : low_tags) {
                low_atoms.push_back(
                    atoms != nullptr ? gravity_atom_lookup(atoms, lt.data(), lt.size())
                                     : GRAVITY_ATOM_INVALID);
            }
            std::vector<GravityNodeId> found_nodes;
            std::vector<GravityNodeId> stk;
            for (GravityNodeId ch = gravity_dom_node_last_child(doc, eff_root);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(doc, ch)) {
                stk.push_back(ch);
            }
            while (!stk.empty()) {
                const GravityNodeId nid = stk.back();
                stk.pop_back();
                if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                    const GravityNamespace ns = gravity_dom_node_namespace(doc, nid);
                    bool matched = false;
                    if (ns == GRAVITY_NS_HTML) {
                        const GravityAtom ln = gravity_dom_node_local_name(doc, nid);
                        for (size_t ti = 0U; ti < low_atoms.size(); ++ti) {
                            if (low_atoms[ti] != GRAVITY_ATOM_INVALID) {
                                if (ln == low_atoms[ti]) { matched = true; break; }
                            } else {
                                const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, nid);
                                if (tsp.data != nullptr &&
                                    gravity_str_eq_ascii_ci(
                                        tsp, GravityStrSpan{low_tags[ti].data(), low_tags[ti].size()})) {
                                    matched = true;
                                    break;
                                }
                            }
                        }
                    } else {
                        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, nid);
                        const std::string_view tsv(tsp.data != nullptr ? tsp.data : "", tsp.length);
                        for (const std::string& rt : raw_tags) {
                            if (tsv == rt) { matched = true; break; }
                        }
                    }
                    if (matched) found_nodes.push_back(nid);
                }
                for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_prev_sibling(doc, ch)) {
                    stk.push_back(ch);
                }
            }
            JSValue arr = JS_NewArray(ctx);
            for (size_t i = 0U; i < found_nodes.size(); ++i) {
                JS_SetPropertyUint32(
                    ctx, arr, static_cast<uint32_t>(i),
                    make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, found_nodes[i]));
            }
            if (cacheable) g_qjs_qsa_cache.put(doc_uid, doc, cur_ver, eff_root, trimmed, std::move(found_nodes));
            return arr;
        }
    }

    /* Fast native DFS for simple attribute-presence selectors `[attr]`. */
    {
        std::string raw_attr, low_attr;
        if (parse_simple_attr_presence_selector(trimmed, raw_attr, low_attr)) {
            const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
            const GravityAtom a_low = (atoms != nullptr)
                                          ? gravity_atom_lookup(atoms, low_attr.data(), low_attr.size())
                                          : GRAVITY_ATOM_INVALID;
            const GravityAtom a_raw = (atoms != nullptr)
                                          ? gravity_atom_lookup(atoms, raw_attr.data(), raw_attr.size())
                                          : GRAVITY_ATOM_INVALID;
            std::vector<GravityNodeId> found_nodes;
            std::vector<GravityNodeId> stk;
            for (GravityNodeId ch = gravity_dom_node_last_child(doc, eff_root);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(doc, ch)) {
                stk.push_back(ch);
            }
            while (!stk.empty()) {
                const GravityNodeId nid = stk.back();
                stk.pop_back();
                if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                    const bool is_html = (gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML);
                    bool has_it = false;
                    if (is_html) {
                        if (a_low != GRAVITY_ATOM_INVALID) {
                            has_it = gravity_dom_element_has_attr(doc, nid, a_low);
                        } else {
                            const size_t ac = gravity_dom_element_attr_count(doc, nid);
                            for (size_t ai = 0U; ai < ac; ++ai) {
                                GravityAttrView av{};
                                if (gravity_dom_element_attr_at(doc, nid, ai, &av) &&
                                    av.ns == GRAVITY_NS_NONE &&
                                    gravity_str_eq_ascii_ci(
                                        av.name_str, GravityStrSpan{low_attr.data(), low_attr.size()})) {
                                    has_it = true;
                                    break;
                                }
                            }
                        }
                    } else if (a_raw != GRAVITY_ATOM_INVALID) {
                        has_it = gravity_dom_element_has_attr(doc, nid, a_raw);
                    } else {
                        const size_t ac = gravity_dom_element_attr_count(doc, nid);
                        for (size_t ai = 0U; ai < ac; ++ai) {
                            GravityAttrView av{};
                            if (gravity_dom_element_attr_at(doc, nid, ai, &av) &&
                                av.ns == GRAVITY_NS_NONE &&
                                std::string_view(av.name_str.data != nullptr ? av.name_str.data : "",
                                                 av.name_str.length) == raw_attr) {
                                has_it = true;
                                break;
                            }
                        }
                    }
                    if (has_it) found_nodes.push_back(nid);
                }
                for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_prev_sibling(doc, ch)) {
                    stk.push_back(ch);
                }
            }
            JSValue arr = JS_NewArray(ctx);
            for (size_t i = 0U; i < found_nodes.size(); ++i) {
                JS_SetPropertyUint32(
                    ctx, arr, static_cast<uint32_t>(i),
                    make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, found_nodes[i]));
            }
            if (cacheable) g_qjs_qsa_cache.put(doc_uid, doc, cur_ver, eff_root, trimmed, std::move(found_nodes));
            return arr;
        }
    }

    const GravityCssSelectorList* sel = g_qjs_selector_cache.get_or_parse(sel_str);
    if (sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }

    /* Fast ID-anchored subtree narrowing for `#id <descendant>` selectors on connected trees. */
    GravityNodeId query_root = root;
    const bool root_connected_to_doc =
        (eff_root == doc_root || gravity_dom_tree_root(doc, eff_root) == doc_root);
    if (!is_quirks && root_connected_to_doc) {
        std::string_view anchor_id;
        GravityNodeId anchor_node = GRAVITY_NODE_INVALID;
        if (extract_leading_descendant_id(trimmed, anchor_id) &&
            g_qjs_doc_id_cache.lookup_unique_large(doc, doc_uid, anchor_id, anchor_node)) {
            if (anchor_node == GRAVITY_NODE_INVALID) {
                if (cacheable) g_qjs_qsa_cache.put(doc_uid, doc, cur_ver, eff_root, trimmed, {});
                return JS_NewArray(ctx);
            }
            bool anchor_under_root = (eff_root == doc_root);
            if (!anchor_under_root) {
                for (GravityNodeId p = anchor_node; p != GRAVITY_NODE_INVALID;
                     p = gravity_dom_node_parent(doc, p)) {
                    if (p == eff_root) { anchor_under_root = true; break; }
                }
            }
            if (anchor_under_root) {
                query_root = anchor_node;
            }
        }
    }

    JSValue arr = JS_NewArray(ctx);
    std::vector<GravityNodeId> cached_vec;
    size_t count = 0U;
    std::vector<GravityNodeId> prefiltered_nodes;
    if (query_prefiltered_nodes(doc, eff_root, query_root, trimmed, sel, false, prefiltered_nodes)) {
        count = prefiltered_nodes.size();
        for (size_t i = 0U; i < count; ++i) {
            JS_SetPropertyUint32(
                ctx, arr, static_cast<uint32_t>(i),
                make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, prefiltered_nodes[i]));
        }
        if (cacheable) cached_vec = std::move(prefiltered_nodes);
    } else {
        GravityNodeId* nodes = nullptr;
        if (gravity_css_query_selector_all(sel, doc, query_root, nullptr, &nodes, &count) == GRAVITY_OK) {
            if (cacheable) cached_vec.assign(nodes, nodes + count);
            for (size_t i = 0U; i < count; ++i) {
                JS_SetPropertyUint32(
                    ctx, arr, static_cast<uint32_t>(i),
                    make_doc_node_js(ctx, const_cast<GravityDocument*>(doc), rc, nodes[i]));
            }
            gravity_css_node_list_free(nullptr, nodes);
        }
    }
    if (cacheable) g_qjs_qsa_cache.put(doc_uid, doc, cur_ver, eff_root, trimmed, std::move(cached_vec));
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

JSValue js_elem_get_by_class(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    GravityNodeId root = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr) {
        doc = resolve_this_doc(vm, this_val, &rc);
        if (doc != nullptr) root = gravity_document_root(doc);
    }
    return collect_by_class_js(ctx, doc, rc, root, js_to_std_string(ctx, argv[0]));
}

JSValue js_dom_mutation_version(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewFloat64(ctx, 0.0);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NewFloat64(ctx, 0.0);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    (void)resolve_doc_node(vm, argv[0], &doc, &rc);
    if (doc == nullptr) doc = resolve_this_doc(vm, argv[0], &rc);
    if (doc == nullptr) return JS_NewFloat64(ctx, 0.0);
    return JS_NewFloat64(ctx, static_cast<double>(gravity_dom_style_epoch(doc)));
}

/* Native O(N) C++ DOM scanner for Window named-property & inline on* attribute syncing.
   Avoids creating O(N) JS Element + NamedNodeMap Proxy wrappers on every script/innerHTML. */
JSValue js_native_scan_dom_sync(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    GravityNodeId root = GRAVITY_NODE_INVALID;
    bool is_full_doc = true;
    if (argc >= 1 && !JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0])) {
        root = resolve_doc_node(vm, argv[0], &doc, &rc);
        if (doc == nullptr) {
            doc = resolve_this_doc(vm, argv[0], &rc);
            if (doc != nullptr) root = gravity_document_root(doc);
        } else {
            is_full_doc = (root == gravity_document_root(doc));
        }
    } else {
        doc = get_host_doc(vm);
        if (doc != nullptr) root = gravity_document_root(doc);
    }
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;

    JSValue ids_arr = JS_NewArray(ctx);
    JSValue names_arr = JS_NewArray(ctx);
    JSValue handlers_arr = JS_NewArray(ctx);
    uint32_t ids_i = 0U;
    uint32_t names_i = 0U;
    uint32_t handlers_i = 0U;
    uint32_t frame_cnt = 0U;
    std::unordered_set<std::string> seen_ids;
    std::unordered_set<std::string> seen_names;

    auto is_named_window_tag = [](std::string_view t) noexcept -> bool {
        return t == "img" || t == "form" || t == "embed" || t == "iframe" || t == "object";
    };

    std::vector<GravityNodeId> stk;
    if (is_full_doc) {
        stk.push_back(root);
    } else {
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, root);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityNamespace ns = gravity_dom_node_namespace(doc, nid);
            const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, nid);
            const std::string_view tag_sv(tag_sp.data != nullptr ? tag_sp.data : "", tag_sp.length);
            if (tag_sv == "iframe" || tag_sv == "frame") {
                ++frame_cnt;
            }
            const bool named_tag = is_named_window_tag(tag_sv);
            const bool event_ns = (ns == GRAVITY_NS_HTML || ns == GRAVITY_NS_SVG);
            const size_t nattrs = gravity_dom_element_attr_count(doc, nid);
            JSValue cached_el = JS_UNDEFINED;
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(doc, nid, ai, &av) ||
                    av.name_str.data == nullptr || av.name_str.length == 0U) {
                    continue;
                }
                const std::string_view aname(av.name_str.data, av.name_str.length);
                const std::string_view aval(av.value.data != nullptr ? av.value.data : "", av.value.length);
                if (av.ns == GRAVITY_NS_NONE && av.name == GRAVITY_ATOM_ATTR_ID && !aval.empty()) {
                    if (seen_ids.emplace(aval).second) {
                        JS_SetPropertyUint32(ctx, ids_arr, ids_i++,
                                             JS_NewStringLen(ctx, aval.data(), aval.size()));
                    }
                } else if (named_tag && av.ns == GRAVITY_NS_NONE && aname == "name" && !aval.empty()) {
                    if (seen_names.emplace(aval).second) {
                        JS_SetPropertyUint32(ctx, names_arr, names_i++,
                                             JS_NewStringLen(ctx, aval.data(), aval.size()));
                    }
                }
                constexpr size_t kMinInlineEventAttrLen = 3U;
                constexpr size_t kEventAttrCharIdx2 = 2U;
                if (event_ns && av.ns == GRAVITY_NS_NONE && aname.size() >= kMinInlineEventAttrLen &&
                    (aname[0] == 'o' || aname[0] == 'O') &&
                    (aname[1] == 'n' || aname[1] == 'N') &&
                    ((aname[kEventAttrCharIdx2] >= 'a' && aname[kEventAttrCharIdx2] <= 'z') ||
                     (aname[kEventAttrCharIdx2] >= 'A' && aname[kEventAttrCharIdx2] <= 'Z'))) {
                    std::string low(aname);
                    for (char& ch : low) {
                        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
                    }
                    if (JS_IsUndefined(cached_el)) {
                        cached_el = make_doc_node_js(ctx, doc, rc, nid);
                    }
                    JS_SetPropertyUint32(ctx, handlers_arr, handlers_i++, JS_DupValue(ctx, cached_el));
                    JS_SetPropertyUint32(ctx, handlers_arr, handlers_i++,
                                         JS_NewStringLen(ctx, low.data(), low.size()));
                    JS_SetPropertyUint32(ctx, handlers_arr, handlers_i++,
                                         JS_NewStringLen(ctx, aval.data(), aval.size()));
                }
            }
            if (!JS_IsUndefined(cached_el)) JS_FreeValue(ctx, cached_el);
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }

    constexpr uint32_t kResIdxFrameCnt = 0U;
    constexpr uint32_t kResIdxIds = 1U;
    constexpr uint32_t kResIdxNames = 2U;
    constexpr uint32_t kResIdxHandlers = 3U;
    JSValue out = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, out, kResIdxFrameCnt, JS_NewUint32(ctx, frame_cnt));
    JS_SetPropertyUint32(ctx, out, kResIdxIds, ids_arr);
    JS_SetPropertyUint32(ctx, out, kResIdxNames, names_arr);
    JS_SetPropertyUint32(ctx, out, kResIdxHandlers, handlers_arr);
    return out;
}

/* Single-pass C++ subtree metadata helper for appendChild/insertBefore/removeChild hooks:
   returns [hasStyle, hasFrame, ...ids] without running 3 separate CSS selector queries in JS. */
JSValue js_native_subtree_meta(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId root = resolve_doc_node(vm, argv[0], &doc, &rc);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;
    constexpr int kWantIdsArgCount = 2;
    constexpr uint32_t kSubtreeMetaFirstIdIdx = 2U;
    const bool want_ids = (argc >= kWantIdsArgCount && JS_ToBool(ctx, argv[1]) > 0);
    const GravityNodeKind rk = gravity_dom_node_kind(doc, root);
    if (rk == GRAVITY_NODE_TEXT || rk == GRAVITY_NODE_COMMENT) return JS_NULL;

    bool has_style = (rk == GRAVITY_NODE_DOCUMENT_FRAGMENT);
    bool has_frame = false;
    JSValue out = JS_NewArray(ctx);
    uint32_t out_i = kSubtreeMetaFirstIdIdx;

    std::vector<GravityNodeId> stk{root};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityAtom la = gravity_dom_node_local_name(doc, nid);
            if (la == GRAVITY_ATOM_STYLE) has_style = true;
            const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, nid);
            if (tag_sp.data != nullptr) {
                const std::string_view tsv(tag_sp.data, tag_sp.length);
                if (tsv == "iframe" || tsv == "frame") has_frame = true;
            }
            if (want_ids) {
                GravityStrSpan idsp{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                    idsp.data != nullptr && idsp.length > 0U) {
                    JS_SetPropertyUint32(ctx, out, out_i++,
                                         JS_NewStringLen(ctx, idsp.data, idsp.length));
                }
            }
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    JS_SetPropertyUint32(ctx, out, 0U, JS_NewBool(ctx, has_style));
    JS_SetPropertyUint32(ctx, out, 1U, JS_NewBool(ctx, has_frame));
    return out;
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
    const GravityCssSelectorList* sel = g_qjs_selector_cache.get_or_parse(s);
    if (sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    constexpr size_t kMaxMatchStates = 128U;
    GravityNodeInteractionState states[kMaxMatchStates]{};
    size_t state_count = 0U;
    if (s.find(':') != std::string::npos &&
        vm != nullptr && doc == get_host_doc(vm) && vm->host.get_interaction_states != nullptr) {
        GravityNodeId nids[kMaxMatchStates]{};
        uint32_t bits[kMaxMatchStates]{};
        state_count = vm->host.get_interaction_states(nids, bits, kMaxMatchStates, vm->host.host_ctx);
        for (size_t i = 0U; i < state_count; ++i) {
            states[i].node = nids[i];
            states[i].state_bits = bits[i];
        }
    }
    const bool hit = gravity_css_selector_matches_with_states(
        sel, doc, node, node, state_count > 0U ? states : nullptr, state_count);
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
    const GravityCssSelectorList* sel = g_qjs_selector_cache.get_or_parse(s);
    if (sel == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    constexpr size_t kMaxMatchStates = 128U;
    GravityNodeInteractionState states[kMaxMatchStates]{};
    size_t state_count = 0U;
    if (s.find(':') != std::string::npos &&
        vm != nullptr && doc == get_host_doc(vm) && vm->host.get_interaction_states != nullptr) {
        GravityNodeId nids[kMaxMatchStates]{};
        uint32_t bits[kMaxMatchStates]{};
        state_count = vm->host.get_interaction_states(nids, bits, kMaxMatchStates, vm->host.host_ctx);
        for (size_t i = 0U; i < state_count; ++i) {
            states[i].node = nids[i];
            states[i].state_bits = bits[i];
        }
    }
    GravityNodeId hit = GRAVITY_NODE_INVALID;
    for (GravityNodeId cur = start_node; cur != GRAVITY_NODE_INVALID; cur = gravity_dom_node_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) break;
        if (gravity_css_selector_matches_with_states(
                sel, doc, cur, start_node, state_count > 0U ? states : nullptr, state_count)) {
            hit = cur;
            break;
        }
    }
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
    for (const auto& existing : vm->listeners) {
        if (!existing.removed && existing.target == target && existing.type == type &&
            existing.use_capture == use_capture &&
            JS_VALUE_GET_PTR(existing.fn) == JS_VALUE_GET_PTR(fn) &&
            JS_VALUE_GET_TAG(existing.fn) == JS_VALUE_GET_TAG(fn)) {
            return GRAVITY_OK;
        }
    }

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

JSValue js_doc_ready_state(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm != nullptr && vm->host.get_ready_state != nullptr) {
        const GravityStrSpan sp = vm->host.get_ready_state(vm->host.host_ctx);
        if (sp.data != nullptr && sp.length > 0U) {
            return JS_NewStringLen(ctx, sp.data, sp.length);
        }
    }
    return JS_NewString(ctx, "complete");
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
    invalidate_dom_query_caches();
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
    invalidate_dom_query_caches();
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
    const std::string_view trimmed = trim_sel_ws(sel);
    const bool is_quirks = (gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
    constexpr size_t kMinIdSelLen = 2U;
    const uint64_t doc_uid = (rc != nullptr) ? rc->cache_id : 0ULL;
    if (!is_quirks && trimmed.size() >= kMinIdSelLen && trimmed[0] == '#' &&
        is_simple_ascii_ident_selector(trimmed.substr(1U))) {
        return make_doc_node_js(ctx, doc, rc,
                                g_qjs_doc_id_cache.find_in_document(doc, doc_uid, trimmed.substr(1U)));
    }
    const GravityCssSelectorList* list = g_qjs_selector_cache.get_or_parse(sel);
    if (list == nullptr) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid selector");
    }
    const GravityNodeId doc_root = gravity_document_root(doc);
    std::vector<GravityNodeId> fast_one;
    if (query_prefiltered_nodes(doc, doc_root, doc_root, trimmed, list, true, fast_one)) {
        return make_doc_node_js(ctx, doc, rc, fast_one.empty() ? GRAVITY_NODE_INVALID : fast_one.front());
    }
    const GravityNodeId found = gravity_css_query_selector(list, doc, GRAVITY_NODE_INVALID);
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
    const uint64_t doc_uid = (rc != nullptr) ? rc->cache_id : 0ULL;
    return make_doc_node_js(ctx, doc, rc, g_qjs_doc_id_cache.find_in_document(doc, doc_uid, target_id));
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
    /* WHATWG HTML §4.13.4 / §8.1.7.3: never flush microtasks re-entrantly inside customElements.define();
       whenDefined() promise reactions execute at the next microtask checkpoint after the call stack unwinds. */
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

void register_dom_classes(QuickJsVmState* vm) {
    JS_NewClassID(vm->rt, &vm->element_class_id);
    JSClassDef elem_def{"Element", nullptr, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->element_class_id, &elem_def);

    JS_NewClassID(vm->rt, &vm->detached_doc_class_id);
    JSClassDef ddoc_def{"DOMParserDocument", &detached_doc_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->detached_doc_class_id, &ddoc_def);

    JS_NewClassID(vm->rt, &vm->detached_elem_class_id);
    JSClassDef delem_def{"DOMParserElement", &detached_elem_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->detached_elem_class_id, &delem_def);

    JS_NewClassID(vm->rt, &vm->mo_class_id);
    JSClassDef mo_def{"MutationObserver", &mo_finalizer, &mo_gc_mark, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->mo_class_id, &mo_def);
}

void register_dom_bindings(QuickJsVmState* vm,
                           JSContext* ctx,
                           JSValue global,
                           JSValue* out_el_proto) {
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
    JS_SetPropertyStr(ctx, proto, "getElementsByClassName", JS_NewCFunction(ctx, &js_elem_get_by_class, "getElementsByClassName", 1));
    JS_SetPropertyStr(ctx, proto, "addEventListener", JS_NewCFunction(ctx, &js_elem_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "removeEventListener", JS_NewCFunction(ctx, &js_elem_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "dispatchEvent", JS_NewCFunction(ctx, &js_elem_dispatch_event, "dispatchEvent", 1));
    JS_SetPropertyStr(ctx, proto, "getBoundingClientRect", JS_NewCFunction(ctx, &js_elem_get_bounding_rect, "getBoundingClientRect", 0));
    JS_SetPropertyStr(ctx, proto, "getClientRects", JS_NewCFunction(ctx, &js_elem_get_client_rects, "getClientRects", 0));
    JS_SetPropertyStr(ctx, proto, "focus", JS_NewCFunction(ctx, &js_elem_focus, "focus", 0));
    JS_SetPropertyStr(ctx, proto, "blur", JS_NewCFunction(ctx, &js_elem_blur, "blur", 0));
    JS_SetPropertyStr(ctx, proto, "click", JS_NewCFunction(ctx, &js_elem_click, "click", 0));
    JS_SetPropertyStr(ctx, proto, "attachShadow", JS_NewCFunction(ctx, &js_elem_attach_shadow, "attachShadow", 1));
    JS_SetPropertyStr(ctx, proto, "assignedNodes", JS_NewCFunction(ctx, &js_elem_assigned_nodes, "assignedNodes", 1));
    JS_SetPropertyStr(ctx, proto, "assignedElements", JS_NewCFunction(ctx, &js_elem_assigned_elements, "assignedElements", 1));
    JS_SetPropertyStr(ctx, proto, "getElementById", JS_NewCFunction(ctx, &js_elem_get_element_by_id, "getElementById", 1));

    def_prop(ctx, proto, "id", &js_elem_get_id, &js_elem_set_id);
    def_prop(ctx, proto, "wholeText", &js_text_whole_text, nullptr);
    def_prop(ctx, proto, "ownerDocument", &js_node_get_owner_document, nullptr);
    def_prop(ctx, proto, "className", &js_elem_get_class_name, &js_elem_set_class_name);
    def_prop(ctx, proto, "title", &js_elem_get_title, &js_elem_set_title);
    def_prop(ctx, proto, "rows", &js_table_get_rows, nullptr);
    def_prop(ctx, proto, "cells", &js_table_get_cells, nullptr);
    def_prop(ctx, proto, "tBodies", &js_table_get_tbodies, nullptr);
    def_prop(ctx, proto, "caption", &js_table_get_caption, nullptr);
    def_prop(ctx, proto, "tHead", &js_table_get_thead, nullptr);
    def_prop(ctx, proto, "tFoot", &js_table_get_tfoot, nullptr);
    def_prop(ctx, proto, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(ctx, proto, "innerText", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(ctx, proto, "innerHTML", &js_elem_get_inner_html, &js_elem_set_inner_html);
    def_prop(ctx, proto, "outerHTML", &js_elem_get_outer_html, &js_elem_set_outer_html);
    def_prop(ctx, proto, "tagName", &js_elem_get_tag_name, nullptr);
    def_prop(ctx, proto, "nodeName", &js_elem_get_node_name, nullptr);
    def_prop(ctx, proto, "localName", &js_elem_get_local_name, nullptr);
    def_prop(ctx, proto, "namespaceURI", &js_elem_get_namespace_uri, nullptr);
    def_prop(ctx, proto, "prefix", &js_elem_get_prefix, nullptr);
    def_prop(ctx, proto, "attributes", &js_elem_get_attributes, nullptr);
    def_prop(ctx, proto, "data", &js_elem_get_data, &js_elem_set_data);
    def_prop(ctx, proto, "target", &js_pi_get_target, nullptr);
    def_prop(ctx, proto, "nodeValue", &js_elem_get_data, &js_elem_set_data);
    def_prop(ctx, proto, "length", &js_elem_get_char_length, nullptr);
    def_prop(ctx, proto, "name", &js_doctype_name, nullptr);
    def_prop(ctx, proto, "publicId", &js_doctype_public_id, nullptr);
    def_prop(ctx, proto, "systemId", &js_doctype_system_id, nullptr);
    def_prop(ctx, proto, "href", &js_elem_get_href, &js_elem_set_href);
    def_prop(ctx, proto, "nodeType", &js_elem_get_node_type, nullptr);
    def_prop(ctx, proto, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(ctx, proto, "parentElement", &js_elem_get_parent_element, nullptr);
    def_prop(ctx, proto, "content", &js_elem_get_content, nullptr);
    def_prop(ctx, proto, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(ctx, proto, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(ctx, proto, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(ctx, proto, "lastElementChild", &js_elem_get_last_elem_child, nullptr);
    def_prop(ctx, proto, "childElementCount", &js_elem_get_child_elem_count, nullptr);
    def_prop(ctx, proto, "nextSibling", &js_elem_get_next_sibling, nullptr);
    def_prop(ctx, proto, "nextElementSibling", &js_elem_get_next_elem_sibling, nullptr);
    def_prop(ctx, proto, "previousSibling", &js_elem_get_prev_sibling, nullptr);
    def_prop(ctx, proto, "previousElementSibling", &js_elem_get_prev_elem_sibling, nullptr);
    def_prop(ctx, proto, "children", &js_elem_get_children, nullptr);
    def_prop(ctx, proto, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(ctx, proto, "offsetParent", &js_elem_offset_parent, nullptr);
    def_prop(ctx, proto, "offsetLeft", &js_elem_offset_left, nullptr);
    def_prop(ctx, proto, "offsetTop", &js_elem_offset_top, nullptr);
    def_prop(ctx, proto, "offsetWidth", &js_elem_offset_width, nullptr);
    def_prop(ctx, proto, "offsetHeight", &js_elem_offset_height, nullptr);
    def_prop(ctx, proto, "clientLeft", &js_elem_scroll_client_metric<0>, nullptr);
    def_prop(ctx, proto, "clientTop", &js_elem_scroll_client_metric<1>, nullptr);
    def_prop(ctx, proto, "clientWidth", &js_elem_scroll_client_metric<2>, nullptr);
    def_prop(ctx, proto, "clientHeight", &js_elem_scroll_client_metric<3>, nullptr);
    JS_SetPropertyStr(ctx, proto, "scrollIntoView", JS_NewCFunction(ctx, &js_elem_scroll_into_view, "scrollIntoView", 1));
    def_prop(ctx, proto, "scrollLeft", &js_elem_get_scroll_left, &js_elem_set_scroll_left);
    def_prop(ctx, proto, "scrollTop", &js_elem_get_scroll_top, &js_elem_set_scroll_top);
    def_prop(ctx, proto, "scrollWidth", &js_elem_scroll_client_metric<4>, nullptr);
    def_prop(ctx, proto, "scrollHeight", &js_elem_scroll_client_metric<5>, nullptr);
    def_prop(ctx, proto, "shadowRoot", &js_elem_get_shadow_root, nullptr);
    def_prop(ctx, proto, "host", &js_elem_get_shadow_host, nullptr);
    def_prop(ctx, proto, "mode", &js_elem_get_shadow_mode, nullptr);
    def_prop(ctx, proto, "slot", &js_elem_get_slot_attr, &js_elem_set_slot_attr);
    def_prop(ctx, proto, "assignedSlot", &js_elem_get_assigned_slot, nullptr);
    JS_SetClassProto(ctx, vm->element_class_id, JS_DupValue(ctx, proto));

    JSValue de_proto = JS_NewObject(ctx);
    (void)JS_SetPrototype(ctx, de_proto, proto);
    JS_SetClassProto(ctx, vm->detached_elem_class_id, de_proto);

    JSValue dd_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, dd_proto, "open", JS_NewCFunction(ctx, &js_doc_open, "open", 0));
    JS_SetPropertyStr(ctx, dd_proto, "write", JS_NewCFunction(ctx, &js_doc_write, "write", 1));
    JS_SetPropertyStr(ctx, dd_proto, "close", JS_NewCFunction(ctx, &js_doc_close, "close", 0));
    JS_SetPropertyStr(ctx, dd_proto, "querySelector", JS_NewCFunction(ctx, &js_doc_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, dd_proto, "querySelectorAll", JS_NewCFunction(ctx, &js_doc_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getElementById", JS_NewCFunction(ctx, &js_doc_get_element_by_id, "getElementById", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getElementsByTagName", JS_NewCFunction(ctx, &js_elem_get_by_tag, "getElementsByTagName", 1));
    JS_SetPropertyStr(ctx, dd_proto, "getElementsByTagNameNS", JS_NewCFunction(ctx, &js_elem_get_by_tag_ns, "getElementsByTagNameNS", 2));
    JS_SetPropertyStr(ctx, dd_proto, "getElementsByClassName", JS_NewCFunction(ctx, &js_elem_get_by_class, "getElementsByClassName", 1));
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
    def_prop(ctx, dd_proto, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(ctx, dd_proto, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(ctx, dd_proto, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(ctx, dd_proto, "lastElementChild", &js_elem_get_last_elem_child, nullptr);
    def_prop(ctx, dd_proto, "childElementCount", &js_elem_get_child_elem_count, nullptr);
    def_prop(ctx, dd_proto, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(ctx, dd_proto, "parentElement", &js_elem_get_parent_element, nullptr);
    def_prop(ctx, dd_proto, "ownerDocument", &js_node_get_owner_document, nullptr);
    def_prop(ctx, dd_proto, "URL", &js_doc_get_url, nullptr);
    def_prop(ctx, dd_proto, "documentURI", &js_doc_get_url, nullptr);
    def_prop(ctx, dd_proto, "contentType", &js_doc_get_content_type, nullptr);
    def_prop(ctx, dd_proto, "documentElement", &js_doc_get_elem, nullptr);
    def_prop(ctx, dd_proto, "head", &js_doc_head_single, nullptr);
    def_prop(ctx, dd_proto, "body", &js_doc_body_single, nullptr);
    def_prop(ctx, dd_proto, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(ctx, dd_proto, "children", &js_elem_get_children, nullptr);
    def_prop(ctx, dd_proto, "doctype", &js_doc_doctype, nullptr);
    JS_SetPropertyStr(ctx, dd_proto, "_createDoctype", JS_NewCFunction(ctx, &js_doc_create_doctype, "_createDoctype", 3));
    def_prop(ctx, dd_proto, "compatMode", &js_doc_compat_mode, nullptr);
    def_prop(ctx, dd_proto, "characterSet", &js_doc_charset, nullptr);
    def_prop(ctx, dd_proto, "charset", &js_doc_charset, nullptr);
    def_prop(ctx, dd_proto, "inputEncoding", &js_doc_charset, nullptr);
    def_prop(ctx, dd_proto, "nodeType", &js_elem_get_node_type, nullptr);
    def_prop(ctx, dd_proto, "nodeName", &js_elem_get_node_name, nullptr);
    def_prop(ctx, dd_proto, "nodeValue", &js_elem_get_data, &js_elem_set_data);
    def_prop(ctx, dd_proto, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(ctx, dd_proto, "title", &js_doc_get_title, &js_doc_set_title);
    def_prop(ctx, dd_proto, "defaultView", &js_doc_get_default_view, nullptr);
    JS_SetPropertyStr(ctx, dd_proto, "readyState", JS_NewString(ctx, "complete"));
    JS_SetClassProto(ctx, vm->detached_doc_class_id, JS_DupValue(ctx, dd_proto));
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
    JS_SetPropertyStr(ctx, doc_obj, "getElementsByClassName", JS_NewCFunction(ctx, &js_elem_get_by_class, "getElementsByClassName", 1));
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
    def_prop(ctx, doc_obj, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(ctx, doc_obj, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(ctx, doc_obj, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(ctx, doc_obj, "lastElementChild", &js_elem_get_last_elem_child, nullptr);
    def_prop(ctx, doc_obj, "childElementCount", &js_elem_get_child_elem_count, nullptr);
    def_prop(ctx, doc_obj, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(ctx, doc_obj, "parentElement", &js_elem_get_parent_element, nullptr);
    def_prop(ctx, doc_obj, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(ctx, doc_obj, "children", &js_elem_get_children, nullptr);
    def_prop(ctx, doc_obj, "ownerDocument", &js_node_get_owner_document, nullptr);
    def_prop(ctx, doc_obj, "URL", &js_doc_get_url, nullptr);
    def_prop(ctx, doc_obj, "documentURI", &js_doc_get_url, nullptr);
    def_prop(ctx, doc_obj, "contentType", &js_doc_get_content_type, nullptr);
    JS_SetPropertyStr(ctx, doc_obj, "addEventListener", JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, doc_obj, "removeEventListener", JS_NewCFunction(ctx, &js_doc_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, doc_obj, "dispatchEvent", JS_NewCFunction(ctx, &js_doc_dispatch_event, "dispatchEvent", 1));
    def_prop(ctx, doc_obj, "title", &js_doc_get_title, &js_doc_set_title);
    def_prop(ctx, doc_obj, "defaultView", &js_doc_get_default_view, nullptr);
    def_prop(ctx, doc_obj, "documentElement", &js_doc_get_elem, nullptr);
    def_prop(ctx, doc_obj, "head", &js_doc_head_single, nullptr);
    def_prop(ctx, doc_obj, "body", &js_doc_body_single, nullptr);
    JS_SetPropertyStr(ctx, doc_obj, "_createDoctype", JS_NewCFunction(ctx, &js_doc_create_doctype, "_createDoctype", 3));
    def_prop(ctx, doc_obj, "doctype", &js_doc_doctype, nullptr);
    def_prop(ctx, doc_obj, "compatMode", &js_doc_compat_mode, nullptr);
    def_prop(ctx, doc_obj, "nodeValue", &js_elem_get_data, &js_elem_set_data);
    def_prop(ctx, doc_obj, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(ctx, doc_obj, "characterSet", &js_doc_charset, nullptr);
    def_prop(ctx, doc_obj, "charset", &js_doc_charset, nullptr);
    def_prop(ctx, doc_obj, "inputEncoding", &js_doc_charset, nullptr);
    def_prop(ctx, doc_obj, "currentScript", &js_doc_current_script, nullptr);
    def_prop(ctx, doc_obj, "activeElement", &js_doc_active_element, nullptr);
    def_prop(ctx, doc_obj, "cookie", &js_doc_get_cookie, &js_doc_set_cookie);
    def_prop(ctx, doc_obj, "readyState", &js_doc_ready_state, nullptr);
    JS_SetPropertyStr(ctx, doc_obj, "nodeType", JS_NewInt32(ctx, kDomNodeTypeDocument));
    JS_SetPropertyStr(ctx, doc_obj, "nodeName", JS_NewString(ctx, "#document"));

    JS_SetPropertyStr(ctx, global, "_gravityNativeReplaceChildren", JS_NewCFunction(ctx, &js_native_replace_children, "_gravityNativeReplaceChildren", 2));
    JS_SetPropertyStr(ctx, global, "_gravityNativeMoveBefore", JS_NewCFunction(ctx, &js_native_move_before, "_gravityNativeMoveBefore", 3));
    JS_SetPropertyStr(ctx, global, "_gravityDomVer", JS_NewCFunction(ctx, &js_dom_mutation_version, "_gravityDomVer", 1));
    JS_SetPropertyStr(ctx, global, "_gravityScanSync", JS_NewCFunction(ctx, &js_native_scan_dom_sync, "_gravityScanSync", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySubtreeMeta", JS_NewCFunction(ctx, &js_native_subtree_meta, "_gravitySubtreeMeta", 2));
    JS_SetPropertyStr(ctx, global, "_gravityElProto", JS_DupValue(ctx, proto));
    vm->host_doc_obj = JS_DupValue(ctx, doc_obj);
    JS_SetPropertyStr(ctx, global, "document", doc_obj);
    JS_SetPropertyStr(ctx, global, "addEventListener", JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, global, "removeEventListener", JS_NewCFunction(ctx, &js_doc_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, global, "dispatchEvent", JS_NewCFunction(ctx, &js_doc_dispatch_event, "dispatchEvent", 1));
    JS_SetPropertyStr(ctx, global, "MutationObserver", JS_NewCFunction2(ctx, &js_mo_ctor, "MutationObserver", 1, JS_CFUNC_constructor, 0));

    JSValue ce_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ce_obj, "define", JS_NewCFunction(ctx, &js_custom_elements_define, "define", 3));
    JS_SetPropertyStr(ctx, ce_obj, "get", JS_NewCFunction(ctx, &js_custom_elements_get, "get", 1));
    JS_SetPropertyStr(ctx, ce_obj, "whenDefined", JS_NewCFunction(ctx, &js_custom_elements_when_defined, "whenDefined", 1));
    JS_SetPropertyStr(ctx, ce_obj, "upgrade", JS_NewCFunction(ctx, &js_custom_elements_upgrade, "upgrade", 1));
    JS_SetPropertyStr(ctx, global, "customElements", ce_obj);
    JS_SetPropertyStr(ctx, global, "_gravityAllocCustom", JS_NewCFunction(ctx, &js_custom_el_alloc_for_tag, "_gravityAllocCustom", 1));
    JS_SetPropertyStr(ctx, global, "_gravityNewDocument", JS_NewCFunction(ctx, &js_native_new_document, "_gravityNewDocument", 2));
    JS_SetPropertyStr(ctx, global, "DOMParser", JS_NewCFunction2(ctx, &js_dom_parser_ctor, "DOMParser", 0, JS_CFUNC_constructor, 0));
    JS_SetPropertyStr(ctx, global, "XMLSerializer", JS_NewCFunction2(ctx, &js_xml_serializer_ctor, "XMLSerializer", 0, JS_CFUNC_constructor, 0));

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

    JS_SetPropertyStr(ctx, global, "_gravityIsXmlName", JS_NewCFunction(ctx, native_is_xml_name, "_gravityIsXmlName", 1));
    JS_SetPropertyStr(ctx, global, "_gravityValidateAttrNs", JS_NewCFunction(ctx, native_validate_attr_ns, "_gravityValidateAttrNs", 2));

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

    auto native_raw_active = [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = (v != nullptr) ? get_host_doc(v) : nullptr;
        const GravityNodeId raw = raw_active_node(v, doc);
        return (raw != GRAVITY_NODE_INVALID) ? make_element_js(c, raw) : JS_NULL;
    };

    JS_SetPropertyStr(ctx, global, "_gravityShadowIsManual", JS_NewCFunction(ctx, native_shadow_is_manual, "_gravityShadowIsManual", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySlotAssign", JS_NewCFunction(ctx, native_slot_assign, "_gravitySlotAssign", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCopyDocRealm", JS_NewCFunction(ctx, native_copy_doc_realm, "_gravityCopyDocRealm", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySetTopLayer", JS_NewCFunction(ctx, native_set_top_layer, "_gravitySetTopLayer", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCustomState", JS_NewCFunction(ctx, native_custom_state, "_gravityCustomState", 3));
    JS_SetPropertyStr(ctx, global, "_gravitySetPopoverOpen", JS_NewCFunction(ctx, native_set_popover_open, "_gravitySetPopoverOpen", 2));
    JS_SetPropertyStr(ctx, global, "_gravityRawActiveElement", JS_NewCFunction(ctx, native_raw_active, "_gravityRawActiveElement", 0));
    JS_SetPropertyStr(ctx, global, "_gravityClearFocus", JS_NewCFunction(ctx, native_clear_focus, "_gravityClearFocus", 0));
    JS_SetPropertyStr(ctx, global, "_gravitySetTargetFrag", JS_NewCFunction(ctx, native_set_target_frag, "_gravitySetTargetFrag", 1));
    JS_SetPropertyStr(ctx, global, "_gravityRegisterDocRealm", JS_NewCFunction(ctx, native_register_doc_realm, "_gravityRegisterDocRealm", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCeDefineInDoc", JS_NewCFunction(ctx, native_ce_define_in_doc, "_gravityCeDefineInDoc", 4));
    JS_SetPropertyStr(ctx, global, "_gravityCeGetInDoc", JS_NewCFunction(ctx, native_ce_get_in_doc, "_gravityCeGetInDoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCeWhenDefinedInDoc", JS_NewCFunction(ctx, native_ce_when_defined_in_doc, "_gravityCeWhenDefinedInDoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityCeUpgradeInDoc", JS_NewCFunction(ctx, native_ce_upgrade_in_doc, "_gravityCeUpgradeInDoc", 2));

    if (out_el_proto != nullptr) *out_el_proto = proto;
    else JS_FreeValue(ctx, proto);
}

void install_dom_post_boot(QuickJsVmState*) {}

/* dataset, DOMTokenList, EventTarget/Event hierarchy, HTMLElement, TextEncoder/Decoder */
void append_dom_boot_dataset_events_html_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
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
        "    _write(v){ let _hadTr = false; if (this._attr === 'class' && globalThis._gravityPreClassSnap && this._el && this._el.isConnected) { const _rs = this._el.getAttributeNS ? (this._el.getAttributeNS(null, 'style') || '') : ''; if (_rs.indexOf('transition') >= 0 || !globalThis._gravityNodeMayHaveTransition || globalThis._gravityNodeMayHaveTransition(this._el)) _hadTr = globalThis._gravityPreClassSnap(this._el); } this._el.setAttribute(this._attr, String(v)); if (_hadTr && globalThis._gravityPostClassSnap) globalThis._gravityPostClassSnap(this._el); }\n"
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
        "  Object.defineProperty(Event.prototype, 'pseudoTarget', { get(){ return null; }, configurable: true });\n"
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
        "  class PointerEvent extends MouseEvent { constructor(t, o){ super(t, o); this.pointerId=(o&&o.pointerId)||0; this.pointerType=(o&&o.pointerType)||''; this.isPrimary=!!(o&&o.isPrimary); } }\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
#if defined(_WIN32)
        "  globalThis.navigator = { userAgent: 'Gravity/0.1', platform: 'Win32', appCodeName: 'Mozilla', appName: 'Netscape', appVersion: '5.0', product: 'Gecko', vendor: '', onLine: true, cookieEnabled: true, hardwareConcurrency: 4, language: 'en-US', languages: Object.freeze(['en-US', 'en']) };\n"
#elif defined(__APPLE__)
        "  globalThis.navigator = { userAgent: 'Gravity/0.1', platform: 'MacIntel', appCodeName: 'Mozilla', appName: 'Netscape', appVersion: '5.0', product: 'Gecko', vendor: '', onLine: true, cookieEnabled: true, hardwareConcurrency: 4, language: 'en-US', languages: Object.freeze(['en-US', 'en']) };\n"
#else
        "  globalThis.navigator = { userAgent: 'Gravity/0.1', platform: 'Linux x86_64', appCodeName: 'Mozilla', appName: 'Netscape', appVersion: '5.0', product: 'Gecko', vendor: '', onLine: true, cookieEnabled: true, hardwareConcurrency: 4, language: 'en-US', languages: Object.freeze(['en-US', 'en']) };\n"
#endif
        "  globalThis.history = { length: 1, pushState(){}, replaceState(){} };\n";
    out.append(kChunk1);
}

/* HTMLCollection, NodeList, reportError, docProtoMixin, AbstractRange */
void append_dom_boot_collections_doc_mixin_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  const makeLiveColl = (fetcher, isNodeList=false, anchor=null) => {\n"
        "    const target = Object.create(isNodeList ? NodeList.prototype : HTMLCollection.prototype);\n"
        "    const isIdxP = p => typeof p === 'string' && /^(0|[1-9]\\d*)$/.test(p) && Number(p) < 4294967295;\n"
        "    const domVerFn = globalThis._gravityDomVer;\n"
        "    let _cVer = -1, _cArr = null;\n"
        "    const getArr = () => {\n"
        "      const v = (anchor && domVerFn) ? domVerFn(anchor) : 0;\n"
        "      if (v > 0 && v === _cVer && _cArr !== null) return _cArr;\n"
        "      const a = fetcher();\n"
        "      if (v > 0) { _cVer = v; _cArr = a; } else { _cVer = -1; _cArr = null; }\n"
        "      return a;\n"
        "    };\n"
        "    const pxy = new Proxy(target, {\n"
        "      get(t, p, r){\n"
        "        if (p === 'length' && r !== pxy) throw new TypeError('Illegal invocation');\n"
        "        if (p === 'length') return getArr().length;\n"
        "        if (isIdxP(p)) { const a=getArr(); const idx=Number(p); return idx<a.length?a[idx]:undefined; }\n"
        "        if (typeof p === 'string' && Object.prototype.hasOwnProperty.call(t, p)) return Reflect.get(t, p, r);\n"
        "        if (!isNodeList && typeof p === 'string' && p !== 'item' && p !== 'namedItem') { const el = collNamed(getArr(), p); if (el !== undefined) return el; }\n"
        "        if (p in t) return Reflect.get(t, p, r);\n"
        "        return undefined;\n"
        "      },\n"
        "      set(t, p, v, r){ if(r !== pxy) { Object.defineProperty(r, p, { value: v, writable: true, enumerable: true, configurable: true }); return true; } if(isIdxP(p) || (!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(getArr(), p)!==undefined)) return false; return Reflect.set(t, p, v, t); },\n"
        "      deleteProperty(t, p){ if(isIdxP(p) && Number(p)<getArr().length) return false; if(!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(getArr(), p)!==undefined) return false; return Reflect.deleteProperty(t, p); },\n"
        "      defineProperty(t, p, d){ if(isIdxP(p) || (!isNodeList && typeof p==='string' && !Object.prototype.hasOwnProperty.call(t, p) && collNamed(getArr(), p)!==undefined)) return false; return Reflect.defineProperty(t, p, d); },\n"
        "      has(t, p){ if(p==='length'||p==='item'||(!isNodeList&&p==='namedItem')) return true; const a=getArr(); if(isIdxP(p)) return Number(p)<a.length; if(!isNodeList && typeof p==='string'&&collNamed(a, p)!==undefined) return true; return p in t; },\n"
        "      ownKeys(t){ const a=getArr(); const ks=[]; for(let i=0;i<a.length;i++) ks.push(String(i)); if(!isNodeList){ for(const nm of collNames(a)) if(!ks.includes(nm)) ks.push(nm); } for(const k of Reflect.ownKeys(t)) if(!ks.includes(k)) ks.push(k); return ks; },\n"
        "      getOwnPropertyDescriptor(t, p){ const a=getArr(); if(isIdxP(p)&&Number(p)<a.length) return {enumerable:true,configurable:true,writable:false,value:a[Number(p)]}; if(!isNodeList&&typeof p==='string'&&Object.prototype.hasOwnProperty.call(t, p)) return Reflect.getOwnPropertyDescriptor(t,p); if(!isNodeList&&typeof p==='string'&&p!=='item'&&p!=='namedItem'){ const el=collNamed(a,p); if(el!==undefined) return {enumerable:false,configurable:true,writable:false,value:el}; } return Reflect.getOwnPropertyDescriptor(t,p); }\n"
        "    });\n"
        "    if (!isNodeList) _hcFetch.set(pxy, getArr);\n"
        "    return pxy;\n"
        "  };\n"
        "  const cnCache = new WeakMap(); const chCache = new WeakMap();\n"
        "  const cachedColl = (cache, host, fetcher, isNL) => { let c = cache.get(host); if (!c) { c = makeLiveColl(() => fetcher.call(host), isNL, host); cache.set(host, c); } return c; };\n"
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
        "  const origQSA = ep.querySelectorAll; const origGTN = ep.getElementsByTagName; const origGTNS = ep.getElementsByTagNameNS; const origGBCN = ep.getElementsByClassName;\n"
        "  ep.querySelectorAll = function(s){ return wrapColl(origQSA.call(this, s)); };\n"
        "  ep.getElementsByTagName = function(t){ const s=this, q=String(t); return makeLiveColl(()=>origGTN.call(s, q), false, s); };\n"
        "  ep.getElementsByTagNameNS = function(ns, t){ const s=this, q=String(t); return makeLiveColl(()=>origGTNS.call(s, ns, q), false, s); };\n"
        "  ep.getElementsByClassName = function(c){ const s=this, q=String(c); return makeLiveColl(()=>origGBCN.call(s, q), false, s); };\n"
        "  ep.webkitMatchesSelector = ep.matches;\n"
        "  Object.defineProperty(ep, 'isConnected', { get(){ const r = this.getRootNode({composed: true}); return !!r && r.nodeType === 9; }, configurable: true });\n"
        "  const docProtoMixin = obj => {\n"
        "    const dQA = obj.querySelectorAll; const dTN = obj.getElementsByTagName; const dTNS = obj.getElementsByTagNameNS; const dBCN = obj.getElementsByClassName;\n"
        "    if (dQA) obj.querySelectorAll = function(s){ return wrapColl(dQA.call(this, s)); };\n"
        "    if (dTN) obj.getElementsByTagName = function(t){ const s=this, q=String(t); return makeLiveColl(()=>dTN.call(s, q), false, s); };\n"
        "    if (dTNS) obj.getElementsByTagNameNS = function(ns, t){ const s=this, q=String(t); return makeLiveColl(()=>dTNS.call(s, ns, q), false, s); };\n"
        "    if (dBCN) obj.getElementsByClassName = function(c){ const s=this, q=String(c); return makeLiveColl(()=>dBCN.call(s, q), false, s); };\n"
        "    obj.getElementsByName = function(nm){ const s=this; const q=String(nm); return makeLiveColl(()=>Array.from(s.querySelectorAll('[name]')).filter(e=>e.getAttribute('name')===q), true, s); };\n"
        "  };\n"
        "  docProtoMixin(document); docProtoMixin(ddProto);\n"
        "  globalThis.AbstractRange = class AbstractRange {};\n"
        "})(_gravityElProto, _gravityDetachedDocProto, _gravitySetStyle, _gravityTextEncode, _gravityTextDecode);";
    out.append(kChunk);
}

/* Window/Detached event dispatch, Node/Element/Document/Text/Comment constructors */
void append_dom_boot_p24_nodes_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  globalThis._gravityDetachedDispatch = function(ev){ if(!ev||!(ev instanceof globalThis.Event)) throw new TypeError('dispatchEvent requires Event'); if(ev._dispatching||!ev._initialized) throw new DOMException('InvalidStateError','InvalidStateError'); ev._dispatching=true; ev.target=this; ev.srcElement=this; const path=[]; let cur=this; while(cur){ path.push(cur); cur=cur.parentNode; } ev._cp=path; const inShadow=path[path.length-1]&&path[path.length-1].nodeType===11&&('host' in path[path.length-1]); const prevEv=globalThis._gravityCurEv; globalThis._gravityCurEv=inShadow?undefined:ev; try{ for(let i=path.length-1;i>0&&!ev._stopped;i--){ const n=path[i]; ev.eventPhase=1; ev.currentTarget=n; const ls=(n._detLs&&n._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(l.cap){ if(l.once) n.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(n,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } } if(!ev._stopped){ ev.eventPhase=2; ev.currentTarget=this; const ls=(this._detLs&&this._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(l.once) this.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(this,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } if(ev.bubbles){ const isFormEv=(ev.type==='submit'||ev.type==='reset'); for(let i=1;i<path.length&&!ev._stopped;i++){ const n=path[i]; if(isFormEv&&n.nodeType===1&&n.namespaceURI==='http://www.w3.org/1999/xhtml'&&n.localName==='form'){ ev._stopped=true; break; } ev.eventPhase=3; ev.currentTarget=n; const ls=(n._detLs&&n._detLs[ev.type]||[]).slice(); for(const l of ls){ if(ev._stopped_imm) break; if(!l.cap){ if(l.once) n.removeEventListener(ev.type,l.fn,l.cap); if(typeof l.fn==='function') l.fn.call(n,ev); else if(l.fn&&l.fn.handleEvent) l.fn.handleEvent(ev); } } } } } finally { globalThis._gravityCurEv=prevEv; ev.currentTarget=null; ev.eventPhase=0; ev._dispatching=false; } return !ev.defaultPrevented; };\n"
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
        "  globalThis.DocumentType = class DocumentType extends globalThis.Node {};\n";
    out.append(kChunk);
}

/* HTML*Element subclass constructors */
void append_dom_boot_p24_html_ifaces_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  for (const hn of ['HTMLHtmlElement','HTMLHeadElement','HTMLBodyElement','HTMLFrameSetElement','HTMLDirectoryElement','HTMLFontElement','HTMLFrameElement','HTMLLIElement','HTMLParamElement','HTMLDivElement','HTMLSpanElement','HTMLParagraphElement','HTMLAnchorElement','HTMLAreaElement','HTMLLinkElement','HTMLImageElement','HTMLIFrameElement','HTMLScriptElement','HTMLStyleElement','HTMLInputElement','HTMLTextAreaElement','HTMLButtonElement','HTMLFormElement','HTMLTableElement','HTMLTemplateElement','HTMLTitleElement','HTMLMetaElement','HTMLBaseElement','HTMLOutputElement','HTMLUListElement','HTMLOListElement','HTMLDListElement','HTMLPreElement','HTMLQuoteElement','HTMLHRElement','HTMLBRElement','HTMLCanvasElement','HTMLSelectElement','HTMLOptionElement','HTMLOptGroupElement','HTMLLabelElement','HTMLFieldSetElement','HTMLLegendElement','HTMLSourceElement','HTMLTrackElement','HTMLObjectElement','HTMLEmbedElement','HTMLMapElement','HTMLModElement','HTMLTableCaptionElement','HTMLTableColElement','HTMLTableRowElement','HTMLTableSectionElement','HTMLTableCellElement','HTMLDataElement','HTMLDataListElement','HTMLDetailsElement','HTMLDialogElement','HTMLMeterElement','HTMLPictureElement','HTMLProgressElement','HTMLSlotElement','HTMLTimeElement','HTMLHeadingElement']) { globalThis[hn] = class extends globalThis.HTMLElement {}; }\n";
    out.append(kChunk);
}

/* DOMRect, Selection, StaticRange, OpaqueRange, HighlightRegistry */
void append_dom_boot_p24_selection_highlights_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
        "  globalThis.DOMRect = DOMRectReadOnly;\n"
        "  globalThis.NodeList = globalThis._gravityNodeList || Array; globalThis.HTMLCollection = globalThis._gravityHTMLCollection || Array;\n"
        "  const _MATH_AUTO_SINGLES = { 0x131:0x1D6A4, 0x237:0x1D6A5, 0x3F4:0x1D6F3, 0x2207:0x1D6FB, 0x2202:0x1D715, 0x3F5:0x1D716, 0x3D1:0x1D717, 0x3F0:0x1D718, 0x3D5:0x1D719, 0x3F1:0x1D71A, 0x3D6:0x1D71B };\n"
        "  const _mathAutoTransform = str => {\n"
        "    let out = '';\n"
        "    for (const ch of String(str||'')) {\n"
        "      const cp = ch.codePointAt(0);\n"
        "      let mp = _MATH_AUTO_SINGLES[cp];\n"
        "      if (mp === undefined) {\n"
        "        if (cp >= 0x41 && cp <= 0x5A) mp = 0x1D434 + (cp - 0x41);\n"
        "        else if (cp >= 0x61 && cp <= 0x7A) mp = (cp === 0x68) ? 0x210E : (0x1D44E + (cp - 0x61));\n"
        "        else if (cp >= 0x391 && cp <= 0x3A1) mp = 0x1D6E2 + (cp - 0x391);\n"
        "        else if (cp >= 0x3A3 && cp <= 0x3A9) mp = 0x1D6F4 + (cp - 0x3A3);\n"
        "        else if (cp >= 0x3B1 && cp <= 0x3C9) mp = 0x1D6FC + (cp - 0x3B1);\n"
        "      }\n"
        "      out += mp !== undefined ? String.fromCodePoint(mp) : ch;\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _FULL_SIZE_KANA_MAP = { 0x3041:0x3042,0x3043:0x3044,0x3045:0x3046,0x3047:0x3048,0x3049:0x304A,0x3063:0x3064,0x3083:0x3084,0x3085:0x3086,0x3087:0x3088,0x308E:0x308F,0x3095:0x304B,0x3096:0x3051,0x30A1:0x30A2,0x30A3:0x30A4,0x30A5:0x30A6,0x30A7:0x30A8,0x30A9:0x30AA,0x30C3:0x30C4,0x30E3:0x30E4,0x30E5:0x30E6,0x30E7:0x30E8,0x30EE:0x30EF,0x30F5:0x30AB,0x30F6:0x30B1,0x31F0:0x30AF,0x31F1:0x30B7,0x31F2:0x30B9,0x31F3:0x30C8,0x31F4:0x30CC,0x31F5:0x30CF,0x31F6:0x30D2,0x31F7:0x30D5,0x31F8:0x30D8,0x31F9:0x30DB,0x31FA:0x30E0,0x31FB:0x30E9,0x31FC:0x30EA,0x31FD:0x30EB,0x31FE:0x30EC,0x31FF:0x30ED,0x1B132:0x3053,0x1B150:0x3090,0x1B151:0x3091,0x1B152:0x3092,0x1B155:0x30B3,0x1B164:0x30F0,0x1B165:0x30F1,0x1B166:0x30F2,0x1B167:0x30F3,0xFF67:0xFF71,0xFF68:0xFF72,0xFF69:0xFF73,0xFF6A:0xFF74,0xFF6B:0xFF75,0xFF6C:0xFF94,0xFF6D:0xFF95,0xFF6E:0xFF96,0xFF6F:0xFF82 };\n"
        "  const _fullSizeKanaTransform = str => { let out = ''; for (const ch of String(str||'')) { const mp = _FULL_SIZE_KANA_MAP[ch.codePointAt(0)]; out += mp !== undefined ? String.fromCodePoint(mp) : ch; } return out; };\n"
        "  const _selObj = { _rs: [], get rangeCount(){ return this._rs.length; }, get isCollapsed(){ return this._rs.length===0 || this._rs[0].collapsed; }, get anchorNode(){ return this._rs[0]?this._rs[0].startContainer:null; }, get anchorOffset(){ return this._rs[0]?this._rs[0].startOffset:0; }, get focusNode(){ return this._rs[0]?this._rs[0].endContainer:null; }, get focusOffset(){ return this._rs[0]?this._rs[0].endOffset:0; }, getRangeAt(i){ if(i<0||i>=this._rs.length) throw new DOMException('IndexSizeError','IndexSizeError'); return this._rs[i]; }, addRange(r){ if(r) this._rs=[r]; }, removeAllRanges(){ this._rs=[]; }, collapse(n,o=0){ const r=document.createRange(); r.setStart(n,o); this._rs=[r]; }, collapseToStart(){ if(this._rs[0]) this._rs[0].collapse(true); }, collapseToEnd(){ if(this._rs[0]) this._rs[0].collapse(false); }, toString(){ if(!this._rs[0]) return ''; const s=this._rs[0].toString(); const sc=this._rs[0].startContainer; const el=sc?(sc.nodeType===1?sc:sc.parentElement):null; if(el&&globalThis.getComputedStyle){ const tt=globalThis.getComputedStyle(el).getPropertyValue('text-transform'); if(tt==='math-auto') return _mathAutoTransform(s); if(tt==='full-size-kana') return _fullSizeKanaTransform(s); } return s; } };\n"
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
        "  class HighlightRegistry extends Map {\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
        "  const _hlReg = new HighlightRegistry();\n";
    out.append(kChunk1);
}

/* NodeFilter constants */
void append_dom_boot_p24_nodefilter_js(std::string& out) {
    static constexpr std::string_view kChunk =
  "  globalThis.NodeFilter = { SHOW_ALL:4294967295, SHOW_ELEMENT:1, SHOW_ATTRIBUTE:2, SHOW_TEXT:4, SHOW_CDATA_SECTION:8, SHOW_ENTITY_REFERENCE:16, SHOW_ENTITY:32, SHOW_PROCESSING_INSTRUCTION:64, SHOW_COMMENT:128, SHOW_DOCUMENT:256, SHOW_DOCUMENT_TYPE:512, SHOW_DOCUMENT_FRAGMENT:1024, SHOW_NOTATION:2048, FILTER_ACCEPT:1, FILTER_REJECT:2, FILTER_SKIP:3 };\n";
    out.append(kChunk);
}

/* Attr, NamedNodeMap, Range, live mutation hooks, ParentNode/ChildNode */
void append_dom_boot_extras_attr_range_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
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
        "        let refNode = originalSc; while (refNode && refNode.parentNode && refNode.parentNode !== common) refNode = refNode.parentNode;\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
        "  globalThis.Range = Range;\n";
    out.append(kChunk1);
    static constexpr std::string_view kChunk2 =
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
        "  const _hasSubFrame = r => { if(!r||(r.nodeType!==1&&r.nodeType!==11)) return false; if(r.localName==='iframe'||r.localName==='frame') return true; if(!r.firstChild) return false; const m=globalThis._gravitySubtreeMeta?globalThis._gravitySubtreeMeta(r,false):null; return m?!!m[1]:(!!r.firstElementChild&&r.querySelector&&!!r.querySelector('iframe,frame')); };\n"
        "  const ihDesc = Object.getOwnPropertyDescriptor(ep, 'innerHTML');\n"
        "  if (ihDesc && ihDesc.set) Object.defineProperty(ep, 'innerHTML', { get: ihDesc.get, set(v){ if(globalThis._gravityHasOpaqueRanges && globalThis._gravityDisconnectOpaqueRanges){ for(let c=this.firstChild;c;c=c.nextSibling) globalThis._gravityDisconnectOpaqueRanges(c); } const _hadSt=(this.tagName==='STYLE'||_isOrHasStyle(this)); ihDesc.set.call(this, v); if(_hadSt||String(v||'').toLowerCase().indexOf('<style')>=0) globalThis._gravityStyleTextVer=(globalThis._gravityStyleTextVer||0)+1; if(this.isConnected && globalThis._gravitySyncIds) globalThis._gravitySyncIds(this); }, configurable: true });\n"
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
        "  const _isOrHasStyle = n => { if(!n) return false; if(n.tagName==='STYLE'||n.nodeType===11) return true; if(n.nodeType!==1||!n.firstChild) return false; const m=globalThis._gravitySubtreeMeta?globalThis._gravitySubtreeMeta(n,false):null; return m?!!m[0]:(!!n.querySelector&&!!n.querySelector('style')); };\n"
        "  const _bumpStyleIfRel = (par, a, b) => { if ((par && par.tagName === 'STYLE') || _isOrHasStyle(a) || _isOrHasStyle(b)) globalThis._gravityStyleTextVer = (globalThis._gravityStyleTextVer || 0) + 1; };\n"
        "  const hookMut = (obj) => {\n"
        "    const oAC = obj.appendChild, oRC = obj.removeChild, oIB = obj.insertBefore, oRpC = obj.replaceChild, oRem = obj.remove;\n"
        "    const bindMeta = (par, n, m) => { if (m) { if ((par && par.tagName === 'STYLE') || m[0]) globalThis._gravityStyleTextVer = (globalThis._gravityStyleTextVer || 0) + 1; if (par && par.isConnected && globalThis._gravityBindId) { for (let i = 2; i < m.length; i++) globalThis._gravityBindId(m[i]); } if (globalThis._gravitySyncFrames && m[1]) globalThis._gravitySyncFrames(); } else { _bumpStyleIfRel(par, n, null); if (globalThis._gravitySyncFrames && _hasSubFrame(n)) globalThis._gravitySyncFrames(); } };\n"
        "    obj.appendChild = function(n){ if(!validPreInsert(this, n, null, null)) return oAC.call(this, n); _clearRemovedFocus(n); if(_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges){ const idx=_activeRangeCnt>0?_childCountFast(this):0; onPreInsert(this, n, idx); } const m=(n&&(n.nodeType===1||n.nodeType===11)&&globalThis._gravitySubtreeMeta)?globalThis._gravitySubtreeMeta(n, true):null; const r=oAC.call(this, n); if(this.isConnected) _clearNonceRec(n); bindMeta(this, n, m); return r; };\n"
        "    obj.insertBefore = function(n, ref){ if(arguments.length<2||!validPreInsert(this, n, ref, null)) return oIB.apply(this, arguments); _clearRemovedFocus(n); if(_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges){ const idx=ref?childIdx(this, ref):_childCountFast(this); if(idx>=0) onPreInsert(this, n, idx); } const m=(n&&(n.nodeType===1||n.nodeType===11)&&globalThis._gravitySubtreeMeta)?globalThis._gravitySubtreeMeta(n, true):null; const r=oIB.call(this, n, ref); if(this.isConnected) _clearNonceRec(n); bindMeta(this, n, m); return r; };\n"
        "    obj.removeChild = function(n){ if(_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges){ const idx=childIdx(this, n); if(idx>=0){ _clearRemovedFocus(n); onPreRemove(this, n, idx); } } else { _clearRemovedFocus(n); _notifyFrameDetachTree(n); } const m=(n&&(n.nodeType===1||n.nodeType===11)&&globalThis._gravitySubtreeMeta)?globalThis._gravitySubtreeMeta(n, false):null; const r=oRC.call(this, n); if(m){ if((this&&this.tagName==='STYLE')||m[0]) globalThis._gravityStyleTextVer=(globalThis._gravityStyleTextVer||0)+1; if(globalThis._gravitySyncFrames&&m[1]) globalThis._gravitySyncFrames(); } else { _bumpStyleIfRel(this, n, null); if(globalThis._gravitySyncFrames && _hasSubFrame(n)) globalThis._gravitySyncFrames(); } return r; };\n"
        "    obj.replaceChild = function(n, oldC){ if(arguments.length<2||!oldC||oldC.parentNode!==this||!validPreInsert(this, n, oldC.nextSibling, oldC)) return oRpC.apply(this, arguments); _clearRemovedFocus(oldC); _clearRemovedFocus(n); const idx=childIdx(this, oldC); if(idx>=0){ if(n===oldC){ onPreRemove(this, oldC, idx); forEachRangeAt([this], r=>{ if(r.startContainer===this&&r.startOffset>idx) r.startOffset++; if(r.endContainer===this&&r.endOffset>idx) r.endOffset++; }); } else { const nAfter=(n.parentNode===this&&childIdx(this,n)>idx)?-1:0; onPreRemove(this, oldC, idx); onPreInsert(this, n, idx, oldC, nAfter); } } const r=oRpC.call(this, n, oldC); _bumpStyleIfRel(this, n, oldC); if(this.isConnected) _clearNonceRec(n); if(globalThis._gravitySyncFrames && (_hasSubFrame(n)||_hasSubFrame(oldC))) globalThis._gravitySyncFrames(); return r; };\n";
    out.append(kChunk2);
    static constexpr std::string_view kChunk3 =
        "    if (oRem) obj.remove = function(){ const p=this.parentNode; _clearRemovedFocus(this); if(p && (_activeRangeCnt>0||globalThis._gravityHasNIs||globalThis._gravityHasOpaqueRanges)){ const idx=childIdx(p, this); if(idx>=0) onPreRemove(p, this, idx); } else { if(p) _notifyFrameDetachTree(this); if(!p && globalThis._gravityHasOpaqueRanges && globalThis._gravityDisconnectOpaqueRanges){ globalThis._gravityDisconnectOpaqueRanges(this); } } const r=oRem.call(this); _bumpStyleIfRel(p, this, null); if(globalThis._gravitySyncFrames && _hasSubFrame(this)) globalThis._gravitySyncFrames(); return r; };\n"
        "  };\n"
        "  hookMut(ep); hookMut(ddProto); hookMut(document);\n"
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
        "  document.append = ep.append; document.prepend = ep.prepend; document.replaceChildren = ep.replaceChildren; document.moveBefore = ep.moveBefore;\n";
    out.append(kChunk3);
}

/* DOMImplementation, relList, document.createEvent map */
void append_dom_boot_extras_domimpl_events_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  };\n";
    out.append(kChunk);
}

/* setupDocExtras (fonts/styleSheets/adoptedStyleSheets/implementation), MutationRecord, global IDs */
void append_dom_boot_extras_doc_ids_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "      const extJson = (dObj === document && typeof globalThis._gravityListPageFontFaces === 'function') ? String(globalThis._gravityListPageFontFaces() || '[]') : '[]';\n"
        "      const combined = parts.join('\\n') + '\\n@@EXT@@' + extJson;\n"
        "      if (combined === _lastCssSig) return;\n"
        "      _lastCssSig = combined;\n"
        "      const winners = new Map(); const order = [];\n"
        "      try {\n"
        "        const extArr = JSON.parse(extJson);\n"
        "        if (Array.isArray(extArr)) {\n"
        "          for (const e of extArr) {\n"
        "            if (!e || !e.fam || !e.srcUrl) continue;\n"
        "            const fk = String(e.fam).toLowerCase() + '|' + String(e.wt||'400') + '|' + String(e.st||'normal');\n"
        "            if (!winners.has(fk)) order.push(fk);\n"
        "            winners.set(fk, { fam: String(e.fam), srcUrl: String(e.srcUrl), cred: String(e.cred||'same-origin'), integ: String(e.integ||''), st: String(e.st||'normal'), wt: String(e.wt||'400'), rk: 0, loaded: !!e.loaded });\n"
        "          }\n"
        "        }\n"
        "      } catch (_) {}\n"
        "      for (const e of _parseFontFacesFromCss(parts.join('\\n'), b)) {\n"
        "        const fk = e.fam.toLowerCase() + '|' + e.wt + '|' + e.st;\n"
        "        const prev = winners.get(fk);\n"
        "        if (!prev) { order.push(fk); winners.set(fk, e); }\n"
        "        else if (e.rk >= prev.rk) { if (prev.loaded && !e.loaded) e.loaded = true; winners.set(fk, e); }\n"
        "      }\n"
        "      const keptManual = _ffList.filter(f => !f._cssRule);\n"
        "      _ffList.length = 0;\n"
        "      for (const mf of keptManual) _ffList.push(mf);\n"
        "      for (const fk of order) {\n"
        "        const e = winners.get(fk);\n"
        "        const k = e.fam + '|' + e.srcUrl + '|' + e.cred + '|' + e.integ;\n"
        "        let ff = _ffCache.get(k);\n"
        "        if (!ff) { ff = new FontFace(e.fam, e.srcUrl, { style: e.st, weight: e.wt, credentials: e.cred, integrity: e.integ }); ff._cssRule = true; _ffCache.set(k, ff); }\n"
        "        if (e.loaded && ff.status !== 'loaded') { ff.status = 'loaded'; if (ff._resLoaded) ff._resLoaded(ff); }\n"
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
  "  let _scrollingElemDef = false;\n"
        "  const _bindNamedWin = nm => {\n"
        "    if (nm && !(nm in globalThis)) {\n"
        "      Object.defineProperty(globalThis, nm, { get(){ const found = globalThis.document.getElementById(nm); if (found) return found.localName==='iframe' ? found.contentWindow : found; const list = globalThis.document.querySelectorAll('img[name],form[name],embed[name],iframe[name],object[name]'); for(const c of list) if(c.getAttribute('name')===nm) return c.localName==='iframe' ? c.contentWindow : c; return undefined; }, set(v){ Object.defineProperty(globalThis, nm, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "    }\n"
        "  };\n"
        "  const _syncFramesCount = fLen => {\n"
        "    while (_maxSyncedFrames < fLen) {\n"
        "      const idx = _maxSyncedFrames++;\n"
        "      Object.defineProperty(globalThis, idx, { get(){ const fs=globalThis.document.querySelectorAll('iframe, frame'); return (fs[idx]&&fs[idx].contentWindow)||undefined; }, set(v){ Object.defineProperty(globalThis, idx, { value: v, writable: true, enumerable: true, configurable: true }); }, configurable: true });\n"
        "    }\n"
        "  };\n"
        "  globalThis._gravitySyncIds = function(rootOpt){\n"
        "    if (!_scrollingElemDef && globalThis.document) {\n"
        "      _scrollingElemDef = true;\n"
        "      Object.defineProperty(globalThis.document, 'scrollingElement', { get(){ return globalThis.document.documentElement || globalThis.document.body; }, configurable: true });\n"
        "    }\n"
        "    if (!globalThis.document || !globalThis._gravityScanSync) return;\n"
        "    const res = globalThis._gravityScanSync(rootOpt || null);\n"
        "    if (!res) return;\n"
        "    const fCnt = res[0];\n"
        "    if (rootOpt) { if (fCnt > 0 && globalThis._gravitySyncFrames) globalThis._gravitySyncFrames(); } else { _syncFramesCount(fCnt); }\n"
        "    const ids = res[1];\n"
        "    for (let i = 0; i < ids.length; i++) globalThis._gravityBindId(ids[i]);\n"
        "    const names = res[2];\n"
        "    for (let i = 0; i < names.length; i++) _bindNamedWin(names[i]);\n"
        "    const hs = res[3];\n"
        "    for (let i = 0; i < hs.length; i += 3) {\n"
        "      const el = hs[i], prop = hs[i + 1], val = hs[i + 2];\n"
        "      try { el[prop] = new Function('event', 'with(this.ownerDocument||document){with(this){' + val + '}}'); } catch (_) {}\n"
        "    }\n"
        "  };\n"
        "})(_gravityElProto, _gravityDetachedDocProto);";
    out.append(kChunk);
}

/* Node.prototype descriptors, baseURI, lookupNamespaceURI, PI pseudo-attrs */
void append_dom_boot_trav_node_pi_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  piP.toggleAttribute = function(n, f){ if(arguments.length<1) throw new TypeError(); const nm=String(n); if(!globalThis._gravityIsXmlName(nm)) throw new DOMException('Invalid PI attribute','InvalidCharacterError'); const m=_parsePseudoAtts(this.data); const has=m.has(nm); if(f===true){ if(!has){ m.set(nm,''); this.data=_serPseudoAtts(m); } return true; } if(f===false){ if(has){ m.delete(nm); this.data=_serPseudoAtts(m); } return false; } if(has){ m.delete(nm); this.data=_serPseudoAtts(m); return false; } m.set(nm,''); this.data=_serPseudoAtts(m); return true; };\n";
    out.append(kChunk);
}

/* CharacterData/Text/ShadowRoot, CustomElementRegistry, elementFromPoint */
void append_dom_boot_trav_shadow_ce_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  for (const pk of ['target','data','length','wholeText','name','publicId','systemId','host','mode']) delete ep[pk];\n";
    out.append(kChunk);
}

/* TreeWalker, NodeIterator, event handler IDL props, HTMLElement popover/internals */
void append_dom_boot_trav_walker_ni_eh_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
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
        "  Object.defineProperty(TreeWalker.prototype, Symbol.toStringTag, { value: 'TreeWalker', configurable: true });\n"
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
        "  for (const wn of ['blur','error','focus','load','resize','scroll','afterprint','beforeprint','beforeunload','hashchange','languagechange','message','messageerror','offline','online','orientationchange','pagehide','pageshow','popstate','rejectionhandled','storage','unhandledrejection','unload']) {\n"
        "    defEH(globalThis, wn, true);\n"
        "    if (globalThis.HTMLBodyElement) defEH(globalThis.HTMLBodyElement.prototype, wn, true);\n"
        "    if (globalThis.HTMLFrameSetElement) defEH(globalThis.HTMLFrameSetElement.prototype, wn, true);\n"
        "  }\n"
        "  if (!('orientation' in globalThis)) Object.defineProperty(globalThis, 'orientation', { get(){ return 0; }, enumerable: true, configurable: true });\n"
        "  for (const en of ['blur','focus','focusin','focusout','click','dblclick','mousedown','mouseup','mousemove','mouseover','mouseout','keydown','keyup','keypress','input','change','submit','reset','toggle','scrollend','animationstart','animationend','animationiteration','transitionend','webkitanimationstart','webkitanimationend','webkitanimationiteration','webkittransitionend']) {\n"
        "    if (!(('on'+en) in globalThis)) defEH(globalThis, en, false);\n"
        "    if (globalThis.HTMLElement) defEH(globalThis.HTMLElement.prototype, en, false);\n"
        "    if (globalThis.SVGElement) defEH(globalThis.SVGElement.prototype, en, false);\n"
        "    if (globalThis.Document && !(('on'+en) in globalThis.Document.prototype)) defEH(globalThis.Document.prototype, en, false);\n"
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
        "    }\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
        "  }\n";
    out.append(kChunk1);
}

/* HTMLSlotElement, HTMLLinkElement dynamic stylesheet/script loader, HTMLMetaElement */
void append_dom_boot_trav_slot_link_meta_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLSlotElement) {\n"
        "    Object.defineProperty(globalThis.HTMLSlotElement.prototype, 'name', { get(){ return this.getAttributeNS(null, 'name') || ''; }, set(v){ this.setAttributeNS(null, 'name', String(v)); }, configurable: true });\n"
        "    globalThis.HTMLSlotElement.prototype.assign = function(...nodes){ if(globalThis._gravitySlotAssign) globalThis._gravitySlotAssign(this, nodes); };\n"
        "  }\n"
        "  if (globalThis.HTMLLinkElement) {\n"
        "    const lp = globalThis.HTMLLinkElement.prototype;\n"
        "    for (const pr of ['rel','title','media','type','as','crossOrigin','integrity','hreflang','referrerPolicy']) Object.defineProperty(lp, pr, { get(){ return this.getAttributeNS(null, pr.toLowerCase()) || ''; }, set(v){ this.setAttributeNS(null, pr.toLowerCase(), String(v)); }, configurable: true });\n"
        "    Object.defineProperty(lp, 'href', { get(){ if(!this.hasAttributeNS(null,'href')) return ''; const raw=this.getAttributeNS(null,'href')||''; try{ const b=(this.ownerDocument&&this.ownerDocument.baseURI)||document.baseURI||'about:blank'; return new URL(raw, b).href; }catch(_){ return raw; } }, set(v){ this.setAttributeNS(null, 'href', String(v)); }, configurable: true });\n"
        "    const _maybeLoadLinkSheet = (node) => {\n"
        "      if (!node || node.nodeType !== 1) return;\n"
        "      const tn = node.tagName;\n"
        "      if (tn !== 'LINK' && !node.firstChild) return;\n"
        "      if (!node.isConnected) return;\n"
        "      const targets = [];\n"
        "      if (tn === 'LINK') targets.push(node);\n"
        "      else if (node.getElementsByTagName) {\n"
        "        const lks = node.getElementsByTagName('link');\n"
        "        for (let i = 0; i < lks.length; i++) targets.push(lks[i]);\n"
        "      }\n"
        "      for (const lk of targets) {\n"
        "        const rel = String(lk.getAttributeNS ? lk.getAttributeNS(null, 'rel') : lk.rel || '').toLowerCase();\n"
        "        const href = lk.href || '';\n"
        "        if (rel !== 'stylesheet' || !href || lk._gravityLinkLoadedHref === href) continue;\n"
        "        lk._gravityLinkLoadedHref = href;\n"
        "        if (lk._gravityPerfRecorded !== href) {\n"
        "          lk._gravityPerfRecorded = href;\n"
        "          if (globalThis._gravityRecordResourceTiming) globalThis._gravityRecordResourceTiming(href, 'link');\n"
        "        }\n"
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
        "  }\n";
    out.append(kChunk);
}

/* HTMLDialogElement, HTMLScriptElement */
void append_dom_boot_trav_dialog_script_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLDialogElement) {\n"
        "    const _focusDialog = d => { const af = d.querySelector ? d.querySelector('[autofocus]') : null; if(af && af.focus) af.focus(); };\n"
        "    Object.defineProperty(globalThis.HTMLDialogElement.prototype, 'open', { get(){ return this.hasAttributeNS(null, 'open'); }, set(v){ if(v) this.setAttributeNS(null, 'open', ''); else this.removeAttributeNS(null, 'open'); }, configurable: true });\n"
        "    globalThis.HTMLDialogElement.prototype.show = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); this.setAttribute('open', ''); _focusDialog(this); };\n"
        "    globalThis.HTMLDialogElement.prototype.showModal = function(){ if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, true); this.setAttribute('open', ''); _focusDialog(this); };\n"
        "    globalThis.HTMLDialogElement.prototype.close = function(rv){ if(rv!==undefined) this.returnValue=String(rv); if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); this.removeAttribute('open'); };\n"
        "    globalThis.HTMLDialogElement.prototype.requestClose = function(rv){ const ce=new globalThis.Event('cancel',{bubbles:false,cancelable:true}); if(this.dispatchEvent(ce)) this.close(rv); };\n"
        "    if (ep.remove) { const _origRm = ep.remove; ep.remove = function(){ if(this.localName==='dialog'&&globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, false); if(globalThis._gravityExitFsIfTarget) globalThis._gravityExitFsIfTarget(this); return _origRm.apply(this, arguments); }; }\n"
        "    if (ep.removeChild) { const _origRC = ep.removeChild; ep.removeChild = function(ch){ if(ch&&ch.localName==='dialog'&&globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(ch, false); if(ch&&globalThis._gravityExitFsIfTarget) globalThis._gravityExitFsIfTarget(ch); return _origRC.apply(this, arguments); }; }\n"
        "  }\n"
        "  if (globalThis.HTMLScriptElement) {\n"
        "    Object.defineProperty(globalThis.HTMLScriptElement.prototype, 'text', { get(){ return this.textContent; }, set(v){ this.textContent = v==null?'':String(v); }, configurable: true });\n"
        "    Object.defineProperty(globalThis.HTMLScriptElement.prototype, 'src', { get(){ const raw = this.getAttribute('src'); if (!raw) return ''; try { const base = (globalThis.document && globalThis.document.baseURI) || (globalThis.location && globalThis.location.href) || ''; return base ? new globalThis.URL(raw, base).href : raw; } catch(_) { return raw; } }, set(v){ this.setAttribute('src', v==null?'':String(v)); }, configurable: true });\n"
        "  }\n";
    out.append(kChunk);
}

/* User interaction dirty tracking, Fullscreen, pseudo(), pointer capture */
void append_dom_boot_trav_user_fs_pointer_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  {\n"
        "    const _uDirty = new WeakSet(); const _uInteracted = new WeakSet();\n"
        "    const _setUI = (el, flag) => { if(!el||el.nodeType!==1) return; if(flag) _uInteracted.add(el); else { _uInteracted.delete(el); _uDirty.delete(el); } if(globalThis._gravitySetInteractionState) globalThis._gravitySetInteractionState(el, 6, !!flag); };\n"
        "    globalThis._gravityMarkUserDirty = el => { if(!el||el.nodeType!==1) return; _uDirty.add(el); };\n"
        "    globalThis._gravitySetUserInteracted = _setUI;\n"
        "    globalThis._gravityFlushUserDirty = el => { if(!el||el.nodeType!==1) return; if(_uDirty.has(el)) { _uDirty.delete(el); _setUI(el, true); } };\n"
        "    globalThis._gravityIsUserInteracted = el => _uInteracted.has(el);\n"
        "    let _fsElem = null;\n"
        "    if (globalThis.Document && !('fullscreenElement' in globalThis.Document.prototype)) {\n"
        "      Object.defineProperty(globalThis.Document.prototype, 'fullscreenElement', { get(){ return _fsElem; }, configurable: true });\n"
        "    }\n"
        "    if (globalThis.Document && !globalThis.Document.prototype.exitFullscreen) {\n"
        "      globalThis.Document.prototype.exitFullscreen = function(){ const prev=_fsElem; _fsElem=null; if(prev&&globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(prev, false); globalThis.setTimeout(()=>{ this.dispatchEvent(new globalThis.Event('fullscreenchange', {bubbles:true})); }, 0); return Promise.resolve(); };\n"
        "    }\n"
        "    globalThis._gravityExitFsIfTarget = el => { if(_fsElem&&(_fsElem===el||(el&&el.contains&&el.contains(_fsElem)))){ const prev=_fsElem; _fsElem=null; if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(prev, false); const doc=prev.ownerDocument||globalThis.document; globalThis.setTimeout(()=>{ if(doc) doc.dispatchEvent(new globalThis.Event('fullscreenchange', {bubbles:true})); }, 0); } };\n"
        "    if (ep && !ep.requestFullscreen) {\n"
        "      ep.requestFullscreen = function(){ const prev=_fsElem; if(prev&&prev!==this&&globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(prev, false); _fsElem=this; if(globalThis._gravitySetTopLayer) globalThis._gravitySetTopLayer(this, true); const doc=this.ownerDocument||globalThis.document; globalThis.setTimeout(()=>{ if(doc) doc.dispatchEvent(new globalThis.Event('fullscreenchange', {bubbles:true})); }, 0); return Promise.resolve(); };\n"
        "    }\n"
        "    if (ep && !ep.pseudo) {\n"
        "      const _pseudoCache = new WeakMap();\n"
        "      ep.pseudo = function(type){ const t=String(type||''); if(t!=='::before'&&t!=='::after') return null; let m=_pseudoCache.get(this); if(!m){ m=Object.create(null); _pseudoCache.set(this, m); } if(!m[t]) m[t]={ type:t, element:this }; return m[t]; };\n"
        "    }\n"
        "    if (ep && !ep.setPointerCapture) {\n"
        "      const _pcMap = new WeakMap();\n"
        "      ep.setPointerCapture = function(id){ let s=_pcMap.get(this); if(!s){ s=new Set(); _pcMap.set(this, s); } s.add(Number(id)); };\n"
        "      ep.releasePointerCapture = function(id){ const s=_pcMap.get(this); if(s) s.delete(Number(id)); };\n"
        "      ep.hasPointerCapture = function(id){ const s=_pcMap.get(this); return !!(s&&s.has(Number(id))); };\n"
        "      if (ep.insertBefore) { const _origIB = ep.insertBefore; ep.insertBefore = function(n, ref){ if(n&&n.nodeType===1) _pcMap.delete(n); return _origIB.apply(this, arguments); }; }\n"
        "    }\n"
        "    if (ep && ep.blur) {\n"
        "      const _origBlur = ep.blur;\n"
        "      ep.blur = function(){ if(globalThis._gravityFlushUserDirty) globalThis._gravityFlushUserDirty(this); return _origBlur.apply(this, arguments); };\n"
        "    }\n"
        "  }\n";
    out.append(kChunk);
}

/* Scroll/focus/rAF fixup, XPathEvaluator/XPathResult, Symbol.toStringTag */
void append_dom_boot_trav_scroll_focus_xpath_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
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
        "  const _xpEvalExpr = (expr, ctx, pos=1, size=1) => {\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
    out.append(kChunk1);
}

} /* namespace gravity::qjs */
