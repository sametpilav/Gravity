#include "quickjs_internal.hpp"

namespace gravity::qjs {

namespace {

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

} /* namespace */

void register_html_forms_bindings(QuickJsVmState*,
                                  JSContext* ctx,
                                  JSValue global,
                                  JSValue el_proto) {
    def_prop(ctx, el_proto, "form", &js_elem_get_form, nullptr);
    def_prop(ctx, el_proto, "value", &js_elem_get_value, &js_elem_set_value);
    def_prop(ctx, el_proto, "checked", &js_elem_get_checked, &js_elem_set_checked);
    def_prop(ctx, el_proto, "disabled", &js_elem_get_disabled, &js_elem_set_disabled);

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

    JS_SetPropertyStr(ctx, global, "_gravityGetFormOwner", JS_NewCFunction(ctx, native_get_form_owner, "_gravityGetFormOwner", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySyncChecked", JS_NewCFunction(ctx, native_sync_checked, "_gravitySyncChecked", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySyncIndet", JS_NewCFunction(ctx, native_sync_indet, "_gravitySyncIndet", 2));
}

void install_html_forms_post_boot(QuickJsVmState*) {}

/* FormData */
void append_html_forms_boot_formdata_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "  }\n";
    out.append(kChunk);
}

/* HTMLOptionElement and HTMLSelectElement */
void append_html_forms_boot_select_option_js(std::string& out) {
    static constexpr std::string_view kChunk =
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
        "      globalThis.HTMLSelectElement.prototype.showPicker = function(){ if(globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(this, true); };\n"
        "    }\n"
        "  }\n";
    out.append(kChunk);
}

/* HTMLFormElement, HTMLSelect/TextArea/InputElement, ValidityState, selection/value range, activation click */
void append_html_forms_boot_form_input_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
        "  if (globalThis.HTMLFormElement) {\n"
        "    Object.defineProperty(globalThis.HTMLFormElement.prototype, 'elements', { get(){ const root=this.getRootNode?this.getRootNode():(this.ownerDocument||globalThis.document); const cands=(root&&root.querySelectorAll)?Array.from(root.querySelectorAll('button,fieldset,input,object,output,select,textarea')):[]; const out=cands.filter(e=>e.form===this); return Object.assign(out, { item(i){ return out[i]||null; }, namedItem(n){ for(const e of out){ if(e.id===n||e.getAttribute('name')===n) return e; } return null; } }); }, configurable: true });\n"
        "    globalThis.HTMLFormElement.prototype.checkValidity = function(){ for(const el of this.elements) if(el.checkValidity && !el.checkValidity()) return false; return true; };\n"
        "    globalThis.HTMLFormElement.prototype.reportValidity = globalThis.HTMLFormElement.prototype.checkValidity;\n"
        "    if (!globalThis.HTMLFormElement.prototype.reset) { globalThis.HTMLFormElement.prototype.reset = function(){ for(const el of this.elements){ if(globalThis._gravitySetUserInteracted) globalThis._gravitySetUserInteracted(el, false); if(el.localName==='input'&&(el.type==='checkbox'||el.type==='radio')) el.checked=el.hasAttribute('checked'); else if('value' in el && el.type!=='submit' && el.type!=='reset') el.value=el.getAttribute('value')||''; } this.dispatchEvent(new globalThis.Event('reset', {bubbles:true})); }; }\n"
        "    if (!globalThis.HTMLFormElement.prototype.requestSubmit) { globalThis.HTMLFormElement.prototype.requestSubmit = function(){ for(const el of this.elements){ if(globalThis._gravitySetUserInteracted) globalThis._gravitySetUserInteracted(el, true); } const ev=new globalThis.Event('submit',{bubbles:true,cancelable:true}); if(this.checkValidity()) this.dispatchEvent(ev); }; }\n"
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
        "    Object.defineProperty(ip, 'validity', { get(){ const el=this; return { get valueMissing(){ const tp=el.type; if(tp==='radio'){ const grp=_radioGroup(el); const anyReq=grp.some(r=>r.required); const anyChk=grp.some(r=>r.checked); return anyReq && !anyChk; } if(tp==='checkbox') return el.required && !el.checked; return el.required && !el.value; }, get typeMismatch(){ return el.type==='email' && el.value!=='' && !String(el.value).includes('@'); }, get badInput(){ const tp=el.type; if(tp==='number'&&el.value!==''){ return !Number.isFinite(Number(el.value)); } return false; }, get rangeUnderflow(){ const tp=el.type; if((tp==='number'||tp==='range')&&el.value!==''){ const v=Number(el.value), mn=Number(el.getAttributeNS(null,'min')); if(el.hasAttributeNS(null,'min')&&Number.isFinite(v)&&Number.isFinite(mn)&&v<mn) return true; } return false; }, get rangeOverflow(){ const tp=el.type; if((tp==='number'||tp==='range')&&el.value!==''){ const v=Number(el.value), mx=Number(el.getAttributeNS(null,'max')); if(el.hasAttributeNS(null,'max')&&Number.isFinite(v)&&Number.isFinite(mx)&&v>mx) return true; } return false; }, get valid(){ return !this.valueMissing && !this.typeMismatch && !this.badInput && !this.rangeUnderflow && !this.rangeOverflow; } }; }, configurable: true });\n"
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
        "          const attrV = c.getAttributeNS(null, prop);\n";
    out.append(kChunk0);
    static constexpr std::string_view kChunk1 =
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
        "    ep.click = function(){ if(this._clickBusy) return; if((this.localName==='input'||this.localName==='button'||this.localName==='select'||this.localName==='textarea')&&this.disabled) return; this._clickBusy=true; try{ if(this.localName==='input'&&this.form){ if(this.type==='submit'&&globalThis._gravitySetUserInteracted){ for(const fctl of this.form.elements||[]) globalThis._gravitySetUserInteracted(fctl, true); } else if(this.type==='reset'&&this.form.reset){ this.form.reset(); } } const ev=new globalThis.MouseEvent('click', { bubbles:true, cancelable:true, composed:true, view:globalThis }); return this.dispatchEvent(ev); } finally { this._clickBusy=false; } };\n"
        "  }\n";
    out.append(kChunk1);
}

} /* namespace gravity::qjs */
