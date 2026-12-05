#ifndef GRAVITY_CORE_ATOM_H
#define GRAVITY_CORE_ATOM_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t GravityAtom;

enum {
    GRAVITY_ATOM_INVALID = 0
};

/**
 * Compile-time known atoms for O(1) integer comparisons across HTML, SVG, MathML, and CSS.
 * Any unknown identifier is interned dynamically into GravityAtomTable starting after
 * GRAVITY_ATOM_BUILTIN_COUNT.
 */
typedef enum GravityBuiltinAtom {
    GRAVITY_ATOM_NONE = 0,
    /* Core HTML structural & document tags */
    GRAVITY_ATOM_HTML,
    GRAVITY_ATOM_HEAD,
    GRAVITY_ATOM_BODY,
    GRAVITY_ATOM_TITLE,
    GRAVITY_ATOM_BASE,
    GRAVITY_ATOM_BASEFONT,
    GRAVITY_ATOM_BGSOUND,
    GRAVITY_ATOM_LINK,
    GRAVITY_ATOM_META,
    GRAVITY_ATOM_STYLE,
    GRAVITY_ATOM_SCRIPT,
    GRAVITY_ATOM_NOSCRIPT,
    GRAVITY_ATOM_TEMPLATE,
    /* HTML flow / phrasing / formatting / special elements */
    GRAVITY_ATOM_A,
    GRAVITY_ATOM_ADDRESS,
    GRAVITY_ATOM_APPLET,
    GRAVITY_ATOM_AREA,
    GRAVITY_ATOM_ARTICLE,
    GRAVITY_ATOM_ASIDE,
    GRAVITY_ATOM_B,
    GRAVITY_ATOM_BIG,
    GRAVITY_ATOM_BLOCKQUOTE,
    GRAVITY_ATOM_BR,
    GRAVITY_ATOM_BUTTON,
    GRAVITY_ATOM_CAPTION,
    GRAVITY_ATOM_CENTER,
    GRAVITY_ATOM_CODE,
    GRAVITY_ATOM_COL,
    GRAVITY_ATOM_COLGROUP,
    GRAVITY_ATOM_DD,
    GRAVITY_ATOM_DETAILS,
    GRAVITY_ATOM_DIALOG,
    GRAVITY_ATOM_DIR,
    GRAVITY_ATOM_DIV,
    GRAVITY_ATOM_DL,
    GRAVITY_ATOM_DT,
    GRAVITY_ATOM_EM,
    GRAVITY_ATOM_EMBED,
    GRAVITY_ATOM_FIELDSET,
    GRAVITY_ATOM_FIGCAPTION,
    GRAVITY_ATOM_FIGURE,
    GRAVITY_ATOM_FONT,
    GRAVITY_ATOM_FOOTER,
    GRAVITY_ATOM_FORM,
    GRAVITY_ATOM_FRAME,
    GRAVITY_ATOM_FRAMESET,
    GRAVITY_ATOM_H1,
    GRAVITY_ATOM_H2,
    GRAVITY_ATOM_H3,
    GRAVITY_ATOM_H4,
    GRAVITY_ATOM_H5,
    GRAVITY_ATOM_H6,
    GRAVITY_ATOM_HEADER,
    GRAVITY_ATOM_HGROUP,
    GRAVITY_ATOM_HR,
    GRAVITY_ATOM_I,
    GRAVITY_ATOM_IFRAME,
    GRAVITY_ATOM_IMAGE,
    GRAVITY_ATOM_IMG,
    GRAVITY_ATOM_INPUT,
    GRAVITY_ATOM_ISINDEX,
    GRAVITY_ATOM_KEYGEN,
    GRAVITY_ATOM_LABEL,
    GRAVITY_ATOM_LI,
    GRAVITY_ATOM_LISTING,
    GRAVITY_ATOM_MAIN,
    GRAVITY_ATOM_MARQUEE,
    GRAVITY_ATOM_MENU,
    GRAVITY_ATOM_MENUITEM,
    GRAVITY_ATOM_NAV,
    GRAVITY_ATOM_NOBR,
    GRAVITY_ATOM_NOEMBED,
    GRAVITY_ATOM_NOFRAMES,
    GRAVITY_ATOM_OBJECT,
    GRAVITY_ATOM_OL,
    GRAVITY_ATOM_OPTGROUP,
    GRAVITY_ATOM_OPTION,
    GRAVITY_ATOM_P,
    GRAVITY_ATOM_PARAM,
    GRAVITY_ATOM_PLAINTEXT,
    GRAVITY_ATOM_PRE,
    GRAVITY_ATOM_RB,
    GRAVITY_ATOM_RP,
    GRAVITY_ATOM_RT,
    GRAVITY_ATOM_RTC,
    GRAVITY_ATOM_RUBY,
    GRAVITY_ATOM_S,
    GRAVITY_ATOM_SEARCH,
    GRAVITY_ATOM_SECTION,
    GRAVITY_ATOM_SELECT,
    GRAVITY_ATOM_SMALL,
    GRAVITY_ATOM_SOURCE,
    GRAVITY_ATOM_SPAN,
    GRAVITY_ATOM_STRIKE,
    GRAVITY_ATOM_STRONG,
    GRAVITY_ATOM_SUMMARY,
    GRAVITY_ATOM_TABLE,
    GRAVITY_ATOM_TBODY,
    GRAVITY_ATOM_TD,
    GRAVITY_ATOM_TEXTAREA,
    GRAVITY_ATOM_TFOOT,
    GRAVITY_ATOM_TH,
    GRAVITY_ATOM_THEAD,
    GRAVITY_ATOM_TR,
    GRAVITY_ATOM_TRACK,
    GRAVITY_ATOM_TT,
    GRAVITY_ATOM_U,
    GRAVITY_ATOM_UL,
    GRAVITY_ATOM_WBR,
    GRAVITY_ATOM_XMP,
    /* Foreign content: SVG & MathML key elements */
    GRAVITY_ATOM_SVG,
    GRAVITY_ATOM_FOREIGN_OBJECT,
    GRAVITY_ATOM_DESC,
    GRAVITY_ATOM_MATH,
    GRAVITY_ATOM_MI,
    GRAVITY_ATOM_MO,
    GRAVITY_ATOM_MN,
    GRAVITY_ATOM_MS,
    GRAVITY_ATOM_MTEXT,
    GRAVITY_ATOM_MGLYPH,
    GRAVITY_ATOM_MALIGNMARK,
    GRAVITY_ATOM_ANNOTATION_XML,
    /* Common HTML attributes */
    GRAVITY_ATOM_ATTR_ID,
    GRAVITY_ATOM_ATTR_CLASS,
    GRAVITY_ATOM_ATTR_TYPE,
    GRAVITY_ATOM_ATTR_NAME,
    GRAVITY_ATOM_ATTR_VALUE,
    GRAVITY_ATOM_ATTR_HREF,
    GRAVITY_ATOM_ATTR_SRC,
    GRAVITY_ATOM_ATTR_REL,
    GRAVITY_ATOM_ATTR_CHARSET,
    GRAVITY_ATOM_ATTR_HTTP_EQUIV,
    GRAVITY_ATOM_ATTR_CONTENT,
    GRAVITY_ATOM_ATTR_ENCODING,
    GRAVITY_ATOM_ATTR_DEFINITION_URL,
    GRAVITY_ATOM_BUILTIN_COUNT,
    /* Canonical alias: element <style> and attribute style="" share atom string "style". */
    GRAVITY_ATOM_ATTR_STYLE = GRAVITY_ATOM_STYLE
} GravityBuiltinAtom;

typedef struct GravityAtomTable GravityAtomTable;

GravityAtomTable* gravity_atom_table_create(const GravityAllocator* allocator, size_t initial_capacity);
void gravity_atom_table_destroy(GravityAtomTable* table);

GravityAtom gravity_atom_intern(GravityAtomTable* table, const char* str, size_t len);
GravityAtom gravity_atom_intern_ascii_lower(GravityAtomTable* table, const char* str, size_t len);
GravityAtom gravity_atom_lookup(const GravityAtomTable* table, const char* str, size_t len);
GravityStrSpan gravity_atom_name(const GravityAtomTable* table, GravityAtom atom);
size_t gravity_atom_count(const GravityAtomTable* table);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_ATOM_H */
