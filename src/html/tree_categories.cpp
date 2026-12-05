#include "tree_state.hpp"

#include <cstring>

namespace gravity::html_internal {

namespace {

bool eq_ci(std::string_view a, std::string_view b_lower) noexcept {
    if (a.size() != b_lower.size()) {
        return false;
    }
    for (size_t i = 0U; i < a.size(); ++i) {
        char ch = a[i];
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
        if (ch != b_lower[i]) {
            return false;
        }
    }
    return true;
}

} /* namespace */

bool is_special_element(GravityNamespace ns, GravityAtom atom) noexcept {
    if (ns == GRAVITY_NS_HTML) {
        switch (atom) {
            case GRAVITY_ATOM_ADDRESS:
            case GRAVITY_ATOM_APPLET:
            case GRAVITY_ATOM_AREA:
            case GRAVITY_ATOM_ARTICLE:
            case GRAVITY_ATOM_ASIDE:
            case GRAVITY_ATOM_BASE:
            case GRAVITY_ATOM_BASEFONT:
            case GRAVITY_ATOM_BGSOUND:
            case GRAVITY_ATOM_BLOCKQUOTE:
            case GRAVITY_ATOM_BODY:
            case GRAVITY_ATOM_BR:
            case GRAVITY_ATOM_BUTTON:
            case GRAVITY_ATOM_CAPTION:
            case GRAVITY_ATOM_CENTER:
            case GRAVITY_ATOM_COL:
            case GRAVITY_ATOM_COLGROUP:
            case GRAVITY_ATOM_DD:
            case GRAVITY_ATOM_DETAILS:
            case GRAVITY_ATOM_DIALOG:
            case GRAVITY_ATOM_DIR:
            case GRAVITY_ATOM_DIV:
            case GRAVITY_ATOM_DL:
            case GRAVITY_ATOM_DT:
            case GRAVITY_ATOM_EMBED:
            case GRAVITY_ATOM_FIELDSET:
            case GRAVITY_ATOM_FIGCAPTION:
            case GRAVITY_ATOM_FIGURE:
            case GRAVITY_ATOM_FOOTER:
            case GRAVITY_ATOM_FORM:
            case GRAVITY_ATOM_FRAME:
            case GRAVITY_ATOM_FRAMESET:
            case GRAVITY_ATOM_H1:
            case GRAVITY_ATOM_H2:
            case GRAVITY_ATOM_H3:
            case GRAVITY_ATOM_H4:
            case GRAVITY_ATOM_H5:
            case GRAVITY_ATOM_H6:
            case GRAVITY_ATOM_HEAD:
            case GRAVITY_ATOM_HEADER:
            case GRAVITY_ATOM_HGROUP:
            case GRAVITY_ATOM_HR:
            case GRAVITY_ATOM_HTML:
            case GRAVITY_ATOM_IFRAME:
            case GRAVITY_ATOM_IMG:
            case GRAVITY_ATOM_INPUT:
            case GRAVITY_ATOM_KEYGEN:
            case GRAVITY_ATOM_LI:
            case GRAVITY_ATOM_LINK:
            case GRAVITY_ATOM_LISTING:
            case GRAVITY_ATOM_MAIN:
            case GRAVITY_ATOM_MARQUEE:
            case GRAVITY_ATOM_MENU:
            case GRAVITY_ATOM_META:
            case GRAVITY_ATOM_NAV:
            case GRAVITY_ATOM_NOEMBED:
            case GRAVITY_ATOM_NOFRAMES:
            case GRAVITY_ATOM_NOSCRIPT:
            case GRAVITY_ATOM_OBJECT:
            case GRAVITY_ATOM_OL:
            case GRAVITY_ATOM_P:
            case GRAVITY_ATOM_PARAM:
            case GRAVITY_ATOM_PLAINTEXT:
            case GRAVITY_ATOM_PRE:
            case GRAVITY_ATOM_SCRIPT:
            case GRAVITY_ATOM_SEARCH:
            case GRAVITY_ATOM_SECTION:
            case GRAVITY_ATOM_SELECT:
            case GRAVITY_ATOM_SOURCE:
            case GRAVITY_ATOM_STYLE:
            case GRAVITY_ATOM_SUMMARY:
            case GRAVITY_ATOM_TABLE:
            case GRAVITY_ATOM_TBODY:
            case GRAVITY_ATOM_TD:
            case GRAVITY_ATOM_TEMPLATE:
            case GRAVITY_ATOM_TEXTAREA:
            case GRAVITY_ATOM_TFOOT:
            case GRAVITY_ATOM_TH:
            case GRAVITY_ATOM_THEAD:
            case GRAVITY_ATOM_TITLE:
            case GRAVITY_ATOM_TR:
            case GRAVITY_ATOM_TRACK:
            case GRAVITY_ATOM_UL:
            case GRAVITY_ATOM_WBR:
            case GRAVITY_ATOM_XMP:
                return true;
            default:
                return false;
        }
    }
    if (ns == GRAVITY_NS_MATHML) {
        return atom == GRAVITY_ATOM_MI || atom == GRAVITY_ATOM_MO ||
               atom == GRAVITY_ATOM_MN || atom == GRAVITY_ATOM_MS ||
               atom == GRAVITY_ATOM_MTEXT || atom == GRAVITY_ATOM_ANNOTATION_XML;
    }
    if (ns == GRAVITY_NS_SVG) {
        return atom == GRAVITY_ATOM_FOREIGN_OBJECT || atom == GRAVITY_ATOM_DESC ||
               atom == GRAVITY_ATOM_TITLE;
    }
    return false;
}

bool is_formatting_element(GravityNamespace ns, GravityAtom atom) noexcept {
    if (ns != GRAVITY_NS_HTML) {
        return false;
    }
    switch (atom) {
        case GRAVITY_ATOM_A:
        case GRAVITY_ATOM_B:
        case GRAVITY_ATOM_BIG:
        case GRAVITY_ATOM_CODE:
        case GRAVITY_ATOM_EM:
        case GRAVITY_ATOM_FONT:
        case GRAVITY_ATOM_I:
        case GRAVITY_ATOM_NOBR:
        case GRAVITY_ATOM_S:
        case GRAVITY_ATOM_SMALL:
        case GRAVITY_ATOM_STRIKE:
        case GRAVITY_ATOM_STRONG:
        case GRAVITY_ATOM_TT:
        case GRAVITY_ATOM_U:
            return true;
        default:
            return false;
    }
}

bool is_html_void_tag(GravityAtom atom) noexcept {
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

bool is_mathml_text_integration_point(GravityNamespace ns, GravityAtom atom) noexcept {
    if (ns != GRAVITY_NS_MATHML) {
        return false;
    }
    return atom == GRAVITY_ATOM_MI || atom == GRAVITY_ATOM_MO ||
           atom == GRAVITY_ATOM_MN || atom == GRAVITY_ATOM_MS ||
           atom == GRAVITY_ATOM_MTEXT;
}

bool is_html_integration_point(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return false;
    }
    const GravityNamespace ns = gravity_dom_node_namespace(doc, node);
    const GravityAtom atom = gravity_dom_node_local_name(doc, node);
    if (ns == GRAVITY_NS_MATHML && atom == GRAVITY_ATOM_ANNOTATION_XML) {
        GravityStrSpan enc{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ENCODING, &enc)) {
            const std::string_view sv(enc.data, enc.length);
            return eq_ci(sv, "text/html") || eq_ci(sv, "application/xhtml+xml");
        }
        return false;
    }
    if (ns == GRAVITY_NS_SVG) {
        return atom == GRAVITY_ATOM_FOREIGN_OBJECT || atom == GRAVITY_ATOM_DESC ||
               atom == GRAVITY_ATOM_TITLE;
    }
    return false;
}

bool is_foreign_breakout_tag(GravityAtom atom, const GravityHtmlToken* tok) noexcept {
    switch (atom) {
        case GRAVITY_ATOM_B:
        case GRAVITY_ATOM_BIG:
        case GRAVITY_ATOM_BLOCKQUOTE:
        case GRAVITY_ATOM_BODY:
        case GRAVITY_ATOM_BR:
        case GRAVITY_ATOM_CENTER:
        case GRAVITY_ATOM_CODE:
        case GRAVITY_ATOM_DD:
        case GRAVITY_ATOM_DIV:
        case GRAVITY_ATOM_DL:
        case GRAVITY_ATOM_DT:
        case GRAVITY_ATOM_EM:
        case GRAVITY_ATOM_EMBED:
        case GRAVITY_ATOM_H1:
        case GRAVITY_ATOM_H2:
        case GRAVITY_ATOM_H3:
        case GRAVITY_ATOM_H4:
        case GRAVITY_ATOM_H5:
        case GRAVITY_ATOM_H6:
        case GRAVITY_ATOM_HEAD:
        case GRAVITY_ATOM_HR:
        case GRAVITY_ATOM_I:
        case GRAVITY_ATOM_IMG:
        case GRAVITY_ATOM_LI:
        case GRAVITY_ATOM_LISTING:
        case GRAVITY_ATOM_MENU:
        case GRAVITY_ATOM_META:
        case GRAVITY_ATOM_NOBR:
        case GRAVITY_ATOM_OL:
        case GRAVITY_ATOM_P:
        case GRAVITY_ATOM_PRE:
        case GRAVITY_ATOM_RUBY:
        case GRAVITY_ATOM_S:
        case GRAVITY_ATOM_SMALL:
        case GRAVITY_ATOM_SPAN:
        case GRAVITY_ATOM_STRONG:
        case GRAVITY_ATOM_STRIKE:
        case GRAVITY_ATOM_TT:
        case GRAVITY_ATOM_U:
        case GRAVITY_ATOM_UL:
            return true;
        default:
            break;
    }
    if (tok != nullptr && tok->tag_name.data != nullptr) {
        const std::string_view name(tok->tag_name.data, tok->tag_name.length);
        if (name == "sub" || name == "sup" || name == "var" || name == "table") {
            return true;
        }
        if (atom == GRAVITY_ATOM_FONT) {
            for (size_t i = 0U; i < tok->attr_count; ++i) {
                const std::string_view an(tok->attrs[i].name.data, tok->attrs[i].name.length);
                if (an == "color" || an == "face" || an == "size") {
                    return true;
                }
            }
        }
    }
    return false;
}

} /* namespace gravity::html_internal */
