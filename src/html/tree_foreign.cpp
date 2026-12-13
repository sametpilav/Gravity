#include "tree_state.hpp"

#include <cstring>

namespace gravity::html_internal {

namespace {

struct CaseMapping {
    const char* lower;
    const char* camel;
};

/* Compact mapping for SVG tag names requiring mixed-case normalization */
constexpr CaseMapping kSvgTagCases[] = {
    {"altglyph", "altGlyph"},
    {"altglyphdef", "altGlyphDef"},
    {"altglyphitem", "altGlyphItem"},
    {"animatecolor", "animateColor"},
    {"animatemotion", "animateMotion"},
    {"animatetransform", "animateTransform"},
    {"clippath", "clipPath"},
    {"foreignobject", "foreignObject"},
    {"glyphref", "glyphRef"},
    {"lineargradient", "linearGradient"},
    {"radialgradient", "radialGradient"},
    {"textpath", "textPath"},
};

constexpr CaseMapping kSvgFeTagSuffixes[] = {
    {"blend", "feBlend"},
    {"colormatrix", "feColorMatrix"},
    {"componenttransfer", "feComponentTransfer"},
    {"composite", "feComposite"},
    {"convolvematrix", "feConvolveMatrix"},
    {"diffuselighting", "feDiffuseLighting"},
    {"displacementmap", "feDisplacementMap"},
    {"distantlight", "feDistantLight"},
    {"dropshadow", "feDropShadow"},
    {"flood", "feFlood"},
    {"funca", "feFuncA"},
    {"funcb", "feFuncB"},
    {"funcg", "feFuncG"},
    {"funcr", "feFuncR"},
    {"gaussianblur", "feGaussianBlur"},
    {"image", "feImage"},
    {"merge", "feMerge"},
    {"mergenode", "feMergeNode"},
    {"morphology", "feMorphology"},
    {"offset", "feOffset"},
    {"pointlight", "fePointLight"},
    {"specularlighting", "feSpecularLighting"},
    {"spotlight", "feSpotLight"},
    {"tile", "feTile"},
    {"turbulence", "feTurbulence"},
};

/* CamelCase suffix decompositions for SVG attributes */
constexpr const char* kSvgAttrCamelEntries[] = {
    "attributeName",      "attributeType",       "baseFrequency",
    "baseProfile",        "calcMode",            "clipPathUnits",
    "diffuseConstant",    "edgeMode",            "filterUnits",
    "glyphRef",           "gradientTransform",   "gradientUnits",
    "kernelMatrix",       "kernelUnitLength",    "keyPoints",
    "keySplines",         "keyTimes",            "lengthAdjust",
    "limitingConeAngle",  "markerHeight",        "markerUnits",
    "markerWidth",        "maskContentUnits",    "maskUnits",
    "numOctaves",         "pathLength",          "patternContentUnits",
    "patternTransform",   "patternUnits",        "pointsAtX",
    "pointsAtY",          "pointsAtZ",           "preserveAlpha",
    "preserveAspectRatio","primitiveUnits",      "refX",
    "refY",               "repeatCount",         "repeatDur",
    "requiredExtensions", "requiredFeatures",    "specularConstant",
    "specularExponent",   "spreadMethod",        "startOffset",
    "stdDeviation",       "stitchTiles",         "surfaceScale",
    "systemLanguage",     "tableValues",         "targetX",
    "targetY",            "textLength",          "viewBox",
    "viewTarget",         "xChannelSelector",    "yChannelSelector",
    "zoomAndPan",
};

bool eq_lower_to_mixed(std::string_view lower_in, const char* mixed) noexcept {
    const size_t n = std::strlen(mixed);
    if (lower_in.size() != n) {
        return false;
    }
    for (size_t i = 0U; i < n; ++i) {
        char m = mixed[i];
        if (m >= 'A' && m <= 'Z') {
            m = static_cast<char>(m + ('a' - 'A'));
        }
        if (lower_in[i] != m) {
            return false;
        }
    }
    return true;
}

} /* namespace */

std::string adjust_svg_tag_name(std::string_view lower_name) {
    if (lower_name.size() > 2U && lower_name[0] == 'f' && lower_name[1] == 'e') {
        const std::string_view tail = lower_name.substr(2U);
        for (const auto& entry : kSvgFeTagSuffixes) {
            if (tail == entry.lower) {
                return entry.camel;
            }
        }
    }
    for (const auto& entry : kSvgTagCases) {
        if (lower_name == entry.lower) {
            return entry.camel;
        }
    }
    return std::string(lower_name);
}

std::string adjust_svg_attr_name(std::string_view lower_name) {
    for (const char* camel : kSvgAttrCamelEntries) {
        if (eq_lower_to_mixed(lower_name, camel)) {
            return camel;
        }
    }
    return std::string(lower_name);
}

std::string adjust_mathml_attr_name(std::string_view lower_name) {
    if (lower_name == "definitionurl") {
        return "definitionURL";
    }
    return std::string(lower_name);
}

void adjust_foreign_attr(std::string_view name_in,
                         GravityNamespace* out_ns,
                         std::string* out_prefix,
                         std::string* out_local) {
    /* Copy first because callers may alias name_in with *out_local. */
    const std::string name(name_in);
    *out_ns = GRAVITY_NS_NONE;
    out_prefix->clear();
    *out_local = name;

    if (std::string_view(name).starts_with("xlink:")) {
        const std::string_view local = std::string_view(name).substr(6U);
        if (local == "actuate" || local == "arcrole" || local == "href" ||
            local == "role" || local == "show" || local == "title" || local == "type") {
            *out_ns = GRAVITY_NS_XLINK;
            *out_prefix = "xlink";
            *out_local = std::string(local);
        }
        return;
    }
    if (name == "xml:lang" || name == "xml:space") {
        *out_ns = GRAVITY_NS_XML;
        *out_prefix = "xml";
        *out_local = std::string(name.substr(4U));
        return;
    }
    if (name == "xmlns:xlink") {
        *out_ns = GRAVITY_NS_XMLNS;
        *out_prefix = "xmlns";
        *out_local = "xlink";
        return;
    }
    if (name == "xmlns") {
        *out_ns = GRAVITY_NS_XMLNS;
        *out_local = "xmlns";
    }
}

bool should_use_foreign_content(const TreeBuilder* tb, const GravityHtmlToken* tok) noexcept {
    if (tb->open_elements.empty()) {
        return false;
    }
    const GravityNodeId adj = tb->adjusted_current_node();
    const GravityNamespace ns = gravity_dom_node_namespace(tb->doc, adj);
    if (ns == GRAVITY_NS_HTML) {
        return false;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        return false;
    }
    const GravityAtom adj_atom = gravity_dom_node_local_name(tb->doc, adj);
    const GravityAtom tok_atom =
        (tok->kind == GRAVITY_HTML_TOK_START_TAG || tok->kind == GRAVITY_HTML_TOK_END_TAG)
            ? gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length)
            : GRAVITY_ATOM_INVALID;

    if (is_mathml_text_integration_point(ns, adj_atom)) {
        if (tok->kind == GRAVITY_HTML_TOK_START_TAG &&
            tok_atom != GRAVITY_ATOM_MGLYPH && tok_atom != GRAVITY_ATOM_MALIGNMARK) {
            return false;
        }
        if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
            return false;
        }
    }
    if (ns == GRAVITY_NS_MATHML && adj_atom == GRAVITY_ATOM_ANNOTATION_XML &&
        tok->kind == GRAVITY_HTML_TOK_START_TAG && tok_atom == GRAVITY_ATOM_SVG) {
        return false;
    }
    if (is_html_integration_point(tb->doc, adj)) {
        if (tok->kind == GRAVITY_HTML_TOK_START_TAG || tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
            return false;
        }
    }
    return true;
}

bool process_foreign_content(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        std::string sanitized;
        sanitized.reserve(tok->data.length);
        bool only_ws = true;
        for (size_t i = 0U; i < tok->data.length; ++i) {
            const char ch = tok->data.data[i];
            if (ch == '\0') {
                record_tree_error(tb);
                sanitized.append("\xEF\xBF\xBD");
            } else {
                if (ch != '\t' && ch != '\n' && ch != '\f' && ch != '\r' && ch != ' ') {
                    only_ws = false;
                }
                sanitized.push_back(ch);
            }
        }
        if (!only_ws) {
            tb->frameset_ok = false;
        }
        insert_character_span(tb, sanitized.data(), sanitized.size());
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom atom =
            gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (is_foreign_breakout_tag(atom, tok)) {
            record_tree_error(tb);
            while (tb->open_elements.size() > 1U) {
                const GravityNodeId cur = tb->current_node();
                const GravityNamespace cns = gravity_dom_node_namespace(tb->doc, cur);
                const GravityAtom ca = gravity_dom_node_local_name(tb->doc, cur);
                if (cns == GRAVITY_NS_HTML ||
                    is_mathml_text_integration_point(cns, ca) ||
                    is_html_integration_point(tb->doc, cur)) {
                    break;
                }
                tb->open_elements.pop_back();
            }
            return process_in_html(tb, tok);
        }
        const GravityNodeId adj = tb->adjusted_current_node();
        const GravityNamespace cur_ns = gravity_dom_node_namespace(tb->doc, adj);
        const GravityNodeId elem = insert_foreign_element(tb, tok, cur_ns, false);
        if (elem != GRAVITY_NODE_INVALID && tok->self_closing) {
            tb->open_elements.pop_back();
            if (cur_ns == GRAVITY_NS_SVG &&
                gravity_dom_node_local_name(tb->doc, elem) == GRAVITY_ATOM_SCRIPT &&
                tb->scripting_enabled && tb->opts.on_script_end != nullptr) {
                tb->paused_for_script = true;
                tb->pending_script_node = elem;
                gravity_html_tokenizer_request_pause(tb->tokenizer);
            }
        }
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const std::string_view end_name(tok->tag_name.data, tok->tag_name.length);
        const GravityAtom end_atom = gravity_atom_lookup(tb->atoms, end_name.data(), end_name.size());
        if (end_atom == GRAVITY_ATOM_BR || end_atom == GRAVITY_ATOM_P) {
            record_tree_error(tb);
            while (tb->open_elements.size() > 1U) {
                const GravityNodeId cur = tb->current_node();
                const GravityNamespace cns = gravity_dom_node_namespace(tb->doc, cur);
                const GravityAtom ca = gravity_dom_node_local_name(tb->doc, cur);
                if (cns == GRAVITY_NS_HTML ||
                    is_mathml_text_integration_point(cns, ca) ||
                    is_html_integration_point(tb->doc, cur)) {
                    break;
                }
                tb->open_elements.pop_back();
            }
            return process_in_html(tb, tok);
        }
        if (end_atom == GRAVITY_ATOM_SCRIPT &&
            gravity_dom_node_namespace(tb->doc, tb->current_node()) == GRAVITY_NS_SVG &&
            gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_SCRIPT) {
            const GravityNodeId script_node = tb->current_node();
            tb->open_elements.pop_back();
            if (tb->scripting_enabled && tb->opts.on_script_end != nullptr) {
                tb->paused_for_script = true;
                tb->pending_script_node = script_node;
                gravity_html_tokenizer_request_pause(tb->tokenizer);
            }
            return true;
        }
        for (size_t i = tb->open_elements.size(); i > 0U; --i) {
            const size_t idx = i - 1U;
            const GravityNodeId n = tb->open_elements[idx];
            if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML) {
                if (i == tb->open_elements.size()) {
                    record_tree_error(tb);
                }
                return process_in_html(tb, tok);
            }
            const GravityStrSpan n_tag = gravity_dom_node_tag_name(tb->doc, n);
            if (gravity_str_eq_ascii_ci(n_tag, GravityStrSpan{end_name.data(), end_name.size()})) {
                if (idx + 1U != tb->open_elements.size()) {
                    record_tree_error(tb);
                }
                while (tb->open_elements.size() > idx) {
                    tb->open_elements.pop_back();
                }
                return true;
            }
            if (idx + 1U == tb->open_elements.size()) {
                record_tree_error(tb);
            }
        }
    }
    return true;
}

} /* namespace gravity::html_internal */
