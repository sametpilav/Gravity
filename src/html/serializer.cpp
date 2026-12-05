#include "gravity/html/html.h"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace {

void append_indent(std::string& out, size_t depth) {
    out.append("| ");
    out.append(depth * 2U, ' ');
}

const char* ns_prefix_for_dump(GravityNamespace ns) noexcept {
    switch (ns) {
        case GRAVITY_NS_SVG: return "svg ";
        case GRAVITY_NS_MATHML: return "math ";
        default: return "";
    }
}

std::string format_attr_name_for_dump(const GravityAttrView& attr) {
    std::string prefix;
    if (attr.ns != GRAVITY_NS_NONE) {
        if (attr.prefix == GRAVITY_ATOM_NONE) {
            /* If prefix stored as text in attr.ns */
        }
    }
    /* Match html5lib tree dump attribute naming: "xlink href", "xml lang", "xmlns xlink" if prefix exists */
    return std::string(attr.name_str.data, attr.name_str.length);
}

bool is_html_void_element(GravityAtom atom) noexcept {
    switch (atom) {
        case GRAVITY_ATOM_AREA:
        case GRAVITY_ATOM_BASE:
        case GRAVITY_ATOM_BASEFONT:
        case GRAVITY_ATOM_BGSOUND:
        case GRAVITY_ATOM_BR:
        case GRAVITY_ATOM_COL:
        case GRAVITY_ATOM_EMBED:
        case GRAVITY_ATOM_FRAME:
        case GRAVITY_ATOM_HR:
        case GRAVITY_ATOM_IMG:
        case GRAVITY_ATOM_INPUT:
        case GRAVITY_ATOM_KEYGEN:
        case GRAVITY_ATOM_LINK:
        case GRAVITY_ATOM_META:
        case GRAVITY_ATOM_PARAM:
        case GRAVITY_ATOM_SOURCE:
        case GRAVITY_ATOM_TRACK:
        case GRAVITY_ATOM_WBR:
            return true;
        default:
            return false;
    }
}

bool is_html_raw_text_element(GravityAtom atom, bool scripting_enabled) noexcept {
    switch (atom) {
        case GRAVITY_ATOM_STYLE:
        case GRAVITY_ATOM_SCRIPT:
        case GRAVITY_ATOM_XMP:
        case GRAVITY_ATOM_IFRAME:
        case GRAVITY_ATOM_NOEMBED:
        case GRAVITY_ATOM_NOFRAMES:
        case GRAVITY_ATOM_PLAINTEXT:
            return true;
        case GRAVITY_ATOM_NOSCRIPT:
            return scripting_enabled;
        default:
            return false;
    }
}

void escape_text(std::string& out, GravityStrSpan s, bool attr_mode) {
    for (size_t i = 0U; i < s.length; ++i) {
        const unsigned char c = static_cast<unsigned char>(s.data[i]);
        if (c == '&') {
            out.append("&amp;");
        } else if (c == 0xC2U && i + 1U < s.length && static_cast<unsigned char>(s.data[i + 1U]) == 0xA0U) {
            out.append("&nbsp;");
            ++i;
        } else if (attr_mode && c == '"') {
            out.append("&quot;");
        } else if (!attr_mode && c == '<') {
            out.append("&lt;");
        } else if (!attr_mode && c == '>') {
            out.append("&gt;");
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
}

GravityStatus copy_string_to_owned_buf(const std::string& s,
                                       const GravityAllocator* allocator,
                                       GravityOwnedBuffer* out_utf8) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    const size_t cap = s.size() + 1U;
    auto* buf = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, cap, alignof(uint8_t)));
    if (buf == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    if (!s.empty()) {
        std::memcpy(buf, s.data(), s.size());
    }
    buf[s.size()] = '\0';
    out_utf8->data = buf;
    out_utf8->length = s.size();
    out_utf8->capacity = cap;
    out_utf8->allocator = alloc;
    return GRAVITY_OK;
}

} /* namespace */

extern "C" {

GravityStatus gravity_html_dump_tree(const GravityDocument* doc,
                                     GravityNodeId root_or_fragment,
                                     const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_utf8) {
    if (doc == nullptr || out_utf8 == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId start =
        root_or_fragment != GRAVITY_NODE_INVALID ? root_or_fragment : gravity_document_root(doc);
    if (start == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    struct DumpFrame {
        GravityNodeId node;
        size_t depth;
        bool is_content_marker;
    };
    std::vector<DumpFrame> stack;
    std::vector<GravityNodeId> children;

    const GravityNodeKind root_kind = gravity_dom_node_kind(doc, start);
    if (root_kind == GRAVITY_NODE_DOCUMENT || root_kind == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
        for (GravityNodeId c = gravity_dom_node_last_child(doc, start);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_prev_sibling(doc, c)) {
            stack.push_back(DumpFrame{c, 0U, false});
        }
    } else {
        stack.push_back(DumpFrame{start, 0U, false});
    }

    std::string out;
    while (!stack.empty()) {
        const DumpFrame frame = stack.back();
        stack.pop_back();

        if (frame.is_content_marker) {
            append_indent(out, frame.depth);
            out.append("content\n");
            const GravityNodeId frag = frame.node;
            for (GravityNodeId c = gravity_dom_node_last_child(doc, frag);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_prev_sibling(doc, c)) {
                stack.push_back(DumpFrame{c, frame.depth + 1U, false});
            }
            continue;
        }

        const GravityNodeKind kind = gravity_dom_node_kind(doc, frame.node);
        switch (kind) {
            case GRAVITY_NODE_DOCUMENT_TYPE: {
                GravityDoctypeView dt{};
                gravity_dom_doctype_info(doc, frame.node, &dt);
                append_indent(out, frame.depth);
                out.append("<!DOCTYPE ");
                if (dt.name.data != nullptr && dt.name.length > 0U) {
                    out.append(dt.name.data, dt.name.length);
                }
                if (dt.public_id.data != nullptr || dt.system_id.data != nullptr) {
                    out.append(" \"");
                    if (dt.public_id.data != nullptr && dt.public_id.length > 0U) {
                        out.append(dt.public_id.data, dt.public_id.length);
                    }
                    out.append("\" \"");
                    if (dt.system_id.data != nullptr && dt.system_id.length > 0U) {
                        out.append(dt.system_id.data, dt.system_id.length);
                    }
                    out.push_back('"');
                }
                out.append(">\n");
                break;
            }
            case GRAVITY_NODE_ELEMENT: {
                const GravityNamespace ns = gravity_dom_node_namespace(doc, frame.node);
                const GravityStrSpan tag = gravity_dom_node_tag_name(doc, frame.node);
                append_indent(out, frame.depth);
                out.push_back('<');
                out.append(ns_prefix_for_dump(ns));
                out.append(tag.data, tag.length);
                out.append(">\n");

                const size_t acount = gravity_dom_element_attr_count(doc, frame.node);
                if (acount > 0U) {
                    struct FormattedAttr {
                        std::string key;
                        std::string val;
                    };
                    std::vector<FormattedAttr> sorted_attrs;
                    sorted_attrs.reserve(acount);
                    for (size_t i = 0U; i < acount; ++i) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(doc, frame.node, i, &av)) {
                            std::string k = format_attr_name_for_dump(av);
                            if (av.prefix != GRAVITY_ATOM_INVALID) {
                                const GravityStrSpan pfx =
                                    gravity_atom_name(gravity_document_atoms_const(doc), av.prefix);
                                if (pfx.data != nullptr && pfx.length > 0U) {
                                    k = std::string(pfx.data, pfx.length) + " " + k;
                                }
                            }
                            sorted_attrs.push_back(
                                FormattedAttr{std::move(k), std::string(av.value.data, av.value.length)});
                        }
                    }
                    std::sort(sorted_attrs.begin(), sorted_attrs.end(),
                              [](const FormattedAttr& a, const FormattedAttr& b) { return a.key < b.key; });
                    for (const auto& sa : sorted_attrs) {
                        append_indent(out, frame.depth + 1U);
                        out.append(sa.key);
                        out.append("=\"");
                        out.append(sa.val);
                        out.append("\"\n");
                    }
                }

                /* Push children in reverse so first child pops first */
                for (GravityNodeId c = gravity_dom_node_last_child(doc, frame.node);
                     c != GRAVITY_NODE_INVALID;
                     c = gravity_dom_node_prev_sibling(doc, c)) {
                    stack.push_back(DumpFrame{c, frame.depth + 1U, false});
                }

                if (ns == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(doc, frame.node) == GRAVITY_ATOM_TEMPLATE) {
                    const GravityNodeId tpl = gravity_dom_template_content(doc, frame.node);
                    if (tpl != GRAVITY_NODE_INVALID) {
                        stack.push_back(DumpFrame{tpl, frame.depth + 1U, true});
                    }
                }
                break;
            }
            case GRAVITY_NODE_TEXT: {
                const GravityStrSpan txt = gravity_dom_node_text(doc, frame.node);
                append_indent(out, frame.depth);
                out.push_back('"');
                out.append(txt.data, txt.length);
                out.append("\"\n");
                break;
            }
            case GRAVITY_NODE_COMMENT: {
                const GravityStrSpan txt = gravity_dom_node_text(doc, frame.node);
                append_indent(out, frame.depth);
                out.append("<!-- ");
                out.append(txt.data, txt.length);
                out.append(" -->\n");
                break;
            }
            case GRAVITY_NODE_PROCESSING_INSTRUCTION: {
                GravityStrSpan target{};
                GravityStrSpan data{};
                gravity_dom_pi_info(doc, frame.node, &target, &data);
                append_indent(out, frame.depth);
                out.append("<?");
                out.append(target.data, target.length);
                out.push_back(' ');
                out.append(data.data, data.length);
                out.append("?>\n");
                break;
            }
            default:
                break;
        }
    }

    if (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    (void)children;
    return copy_string_to_owned_buf(out, allocator, out_utf8);
}

GravityStatus gravity_html_serialize(const GravityDocument* doc,
                                     GravityNodeId node,
                                     const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_utf8) {
    if (doc == nullptr || out_utf8 == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId start =
        node != GRAVITY_NODE_INVALID ? node : gravity_document_root(doc);
    if (start == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    struct SerFrame {
        GravityNodeId node;
        bool closing;
        bool raw_text_parent;
    };
    std::vector<SerFrame> stack;

    const GravityNodeKind root_kind = gravity_dom_node_kind(doc, start);
    if (root_kind == GRAVITY_NODE_DOCUMENT || root_kind == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
        for (GravityNodeId c = gravity_dom_node_last_child(doc, start);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_prev_sibling(doc, c)) {
            stack.push_back(SerFrame{c, false, false});
        }
    } else {
        stack.push_back(SerFrame{start, false, false});
    }

    std::string out;
    while (!stack.empty()) {
        const SerFrame f = stack.back();
        stack.pop_back();

        if (f.closing) {
            const GravityStrSpan tag = gravity_dom_node_tag_name(doc, f.node);
            out.append("</");
            out.append(tag.data, tag.length);
            out.push_back('>');
            continue;
        }

        const GravityNodeKind kind = gravity_dom_node_kind(doc, f.node);
        switch (kind) {
            case GRAVITY_NODE_DOCUMENT_TYPE: {
                GravityDoctypeView dt{};
                gravity_dom_doctype_info(doc, f.node, &dt);
                out.append("<!DOCTYPE ");
                if (dt.name.data != nullptr && dt.name.length > 0U) {
                    out.append(dt.name.data, dt.name.length);
                }
                out.push_back('>');
                break;
            }
            case GRAVITY_NODE_ELEMENT: {
                const GravityNamespace ns = gravity_dom_node_namespace(doc, f.node);
                const GravityAtom atom = gravity_dom_node_local_name(doc, f.node);
                const GravityStrSpan tag = gravity_dom_node_tag_name(doc, f.node);
                out.push_back('<');
                out.append(tag.data, tag.length);
                const size_t acount = gravity_dom_element_attr_count(doc, f.node);
                for (size_t i = 0U; i < acount; ++i) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, f.node, i, &av)) {
                        out.push_back(' ');
                        if (av.prefix != GRAVITY_ATOM_INVALID) {
                            const GravityStrSpan pfx =
                                gravity_atom_name(gravity_document_atoms_const(doc), av.prefix);
                            if (pfx.data != nullptr && pfx.length > 0U) {
                                out.append(pfx.data, pfx.length);
                                out.push_back(':');
                            }
                        }
                        out.append(av.name_str.data, av.name_str.length);
                        out.append("=\"");
                        escape_text(out, av.value, true);
                        out.push_back('"');
                    }
                }
                out.push_back('>');

                if (ns == GRAVITY_NS_HTML && is_html_void_element(atom)) {
                    break;
                }
                if (ns == GRAVITY_NS_HTML &&
                    (atom == GRAVITY_ATOM_PRE || atom == GRAVITY_ATOM_TEXTAREA ||
                     atom == GRAVITY_ATOM_LISTING)) {
                    const GravityNodeId first = gravity_dom_node_first_child(doc, f.node);
                    if (first != GRAVITY_NODE_INVALID &&
                        gravity_dom_node_kind(doc, first) == GRAVITY_NODE_TEXT) {
                        const GravityStrSpan ft = gravity_dom_node_text(doc, first);
                        if (ft.data != nullptr && ft.length > 0U && ft.data[0] == '\n') {
                            out.push_back('\n');
                        }
                    }
                }
                stack.push_back(SerFrame{f.node, true, false});
                const bool raw = (ns == GRAVITY_NS_HTML &&
                                  is_html_raw_text_element(atom, gravity_document_scripting_enabled(doc)));
                GravityNodeId container = f.node;
                if (ns == GRAVITY_NS_HTML && atom == GRAVITY_ATOM_TEMPLATE) {
                    const GravityNodeId tpl = gravity_dom_template_content(doc, f.node);
                    if (tpl != GRAVITY_NODE_INVALID) {
                        container = tpl;
                    }
                }
                for (GravityNodeId c = gravity_dom_node_last_child(doc, container);
                     c != GRAVITY_NODE_INVALID;
                     c = gravity_dom_node_prev_sibling(doc, c)) {
                    stack.push_back(SerFrame{c, false, raw});
                }
                break;
            }
            case GRAVITY_NODE_TEXT: {
                const GravityStrSpan txt = gravity_dom_node_text(doc, f.node);
                if (f.raw_text_parent) {
                    out.append(txt.data, txt.length);
                } else {
                    escape_text(out, txt, false);
                }
                break;
            }
            case GRAVITY_NODE_COMMENT: {
                const GravityStrSpan txt = gravity_dom_node_text(doc, f.node);
                out.append("<!--");
                out.append(txt.data, txt.length);
                out.append("-->");
                break;
            }
            case GRAVITY_NODE_PROCESSING_INSTRUCTION: {
                GravityStrSpan target{};
                GravityStrSpan data{};
                gravity_dom_pi_info(doc, f.node, &target, &data);
                out.append("<?");
                out.append(target.data, target.length);
                if (data.length > 0U) {
                    out.push_back(' ');
                    out.append(data.data, data.length);
                }
                out.append("?>");
                break;
            }
            default:
                break;
        }
    }
    return copy_string_to_owned_buf(out, allocator, out_utf8);
}

GravityStatus gravity_html_get_inner_html(const GravityDocument* doc,
                                          GravityNodeId elem,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_utf8) {
    if (doc == nullptr || elem == GRAVITY_NODE_INVALID || out_utf8 == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind k = gravity_dom_node_kind(doc, elem);
    if (k != GRAVITY_NODE_ELEMENT && k != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        k != GRAVITY_NODE_SHADOW_ROOT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::string acc;
    GravityNodeId container = elem;
    if (k == GRAVITY_NODE_ELEMENT && gravity_dom_node_namespace(doc, elem) == GRAVITY_NS_HTML &&
        gravity_dom_node_local_name(doc, elem) == GRAVITY_ATOM_TEMPLATE) {
        const GravityNodeId tpl = gravity_dom_template_content(doc, elem);
        if (tpl != GRAVITY_NODE_INVALID) {
            container = tpl;
        }
    }
    for (GravityNodeId c = gravity_dom_node_first_child(doc, container);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_next_sibling(doc, c)) {
        GravityOwnedBuffer chunk{};
        const GravityStatus st = gravity_html_serialize(doc, c, allocator, &chunk);
        if (st != GRAVITY_OK) return st;
        if (chunk.data != nullptr && chunk.length > 0U) {
            acc.append(reinterpret_cast<const char*>(chunk.data), chunk.length);
        }
        gravity_owned_buffer_free(&chunk);
    }
    return copy_string_to_owned_buf(acc, allocator, out_utf8);
}

GravityStatus gravity_html_set_inner_html(GravityDocument* doc,
                                          GravityNodeId elem,
                                          const char* html_utf8,
                                          size_t len,
                                          const GravityHtmlParseOptions* opts) {
    if (doc == nullptr || elem == GRAVITY_NODE_INVALID || (html_utf8 == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind k = gravity_dom_node_kind(doc, elem);
    if (k != GRAVITY_NODE_ELEMENT && k != GRAVITY_NODE_SHADOW_ROOT &&
        k != GRAVITY_NODE_DOCUMENT_FRAGMENT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId ctx = (k == GRAVITY_NODE_SHADOW_ROOT) ? gravity_dom_shadow_host(doc, elem) : elem;
    GravityNodeId frag = GRAVITY_NODE_INVALID;
    const GravityStatus pst =
        gravity_html_parse_fragment_utf8(doc, ctx, html_utf8 != nullptr ? html_utf8 : "", len, opts, &frag);
    if (pst != GRAVITY_OK) return pst;

    GravityNodeId target_container = elem;
    if (k == GRAVITY_NODE_ELEMENT && gravity_dom_node_namespace(doc, elem) == GRAVITY_NS_HTML &&
        gravity_dom_node_local_name(doc, elem) == GRAVITY_ATOM_TEMPLATE) {
        const GravityNodeId tpl = gravity_dom_template_content(doc, elem);
        if (tpl != GRAVITY_NODE_INVALID) {
            target_container = tpl;
        }
    }
    while (true) {
        const GravityNodeId first = gravity_dom_node_first_child(doc, target_container);
        if (first == GRAVITY_NODE_INVALID) break;
        gravity_dom_remove_child(doc, first);
    }
    if (frag != GRAVITY_NODE_INVALID) {
        return gravity_dom_append_child(doc, target_container, frag);
    }
    return GRAVITY_OK;
}

GravityStatus gravity_html_get_outer_html(const GravityDocument* doc,
                                          GravityNodeId elem,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_utf8) {
    if (doc == nullptr || elem == GRAVITY_NODE_INVALID || out_utf8 == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    return gravity_html_serialize(doc, elem, allocator, out_utf8);
}

} /* extern "C" */
