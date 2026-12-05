#ifndef GRAVITY_CSS_CSS_H
#define GRAVITY_CSS_CSS_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/dom/dom.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityCssOrigin {
    GRAVITY_CSS_ORIGIN_USER_AGENT = 0,
    GRAVITY_CSS_ORIGIN_USER = 1,
    GRAVITY_CSS_ORIGIN_AUTHOR = 2
} GravityCssOrigin;

typedef enum GravityCssDisplay {
    GRAVITY_DISPLAY_INLINE = 0,
    GRAVITY_DISPLAY_BLOCK,
    GRAVITY_DISPLAY_INLINE_BLOCK,
    GRAVITY_DISPLAY_FLEX,
    GRAVITY_DISPLAY_INLINE_FLEX,
    GRAVITY_DISPLAY_GRID,
    GRAVITY_DISPLAY_INLINE_GRID,
    GRAVITY_DISPLAY_LIST_ITEM,
    GRAVITY_DISPLAY_TABLE,
    GRAVITY_DISPLAY_TABLE_ROW,
    GRAVITY_DISPLAY_TABLE_CELL,
    GRAVITY_DISPLAY_NONE
} GravityCssDisplay;

typedef enum GravityCssPosition {
    GRAVITY_POSITION_STATIC = 0,
    GRAVITY_POSITION_RELATIVE,
    GRAVITY_POSITION_ABSOLUTE,
    GRAVITY_POSITION_FIXED,
    GRAVITY_POSITION_STICKY
} GravityCssPosition;

typedef enum GravityCssBoxSizing {
    GRAVITY_BOX_SIZING_CONTENT_BOX = 0,
    GRAVITY_BOX_SIZING_BORDER_BOX
} GravityCssBoxSizing;

typedef enum GravityCssFloat {
    GRAVITY_FLOAT_NONE = 0,
    GRAVITY_FLOAT_LEFT,
    GRAVITY_FLOAT_RIGHT
} GravityCssFloat;

typedef enum GravityCssClear {
    GRAVITY_CLEAR_NONE = 0,
    GRAVITY_CLEAR_LEFT,
    GRAVITY_CLEAR_RIGHT,
    GRAVITY_CLEAR_BOTH
} GravityCssClear;

typedef enum GravityCssOverflow {
    GRAVITY_OVERFLOW_VISIBLE = 0,
    GRAVITY_OVERFLOW_HIDDEN,
    GRAVITY_OVERFLOW_SCROLL,
    GRAVITY_OVERFLOW_AUTO
} GravityCssOverflow;

typedef enum GravityCssFlexDirection {
    GRAVITY_FLEX_ROW = 0,
    GRAVITY_FLEX_ROW_REVERSE,
    GRAVITY_FLEX_COLUMN,
    GRAVITY_FLEX_COLUMN_REVERSE
} GravityCssFlexDirection;

typedef enum GravityCssFlexWrap {
    GRAVITY_FLEX_NOWRAP = 0,
    GRAVITY_FLEX_WRAP,
    GRAVITY_FLEX_WRAP_REVERSE
} GravityCssFlexWrap;

typedef enum GravityCssAlign {
    GRAVITY_ALIGN_STRETCH = 0,
    GRAVITY_ALIGN_FLEX_START,
    GRAVITY_ALIGN_FLEX_END,
    GRAVITY_ALIGN_CENTER,
    GRAVITY_ALIGN_SPACE_BETWEEN,
    GRAVITY_ALIGN_SPACE_AROUND,
    GRAVITY_ALIGN_SPACE_EVENLY,
    GRAVITY_ALIGN_BASELINE
} GravityCssAlign;

typedef enum GravityCssTextAlign {
    GRAVITY_TEXT_ALIGN_LEFT = 0,
    GRAVITY_TEXT_ALIGN_RIGHT,
    GRAVITY_TEXT_ALIGN_CENTER,
    GRAVITY_TEXT_ALIGN_JUSTIFY
} GravityCssTextAlign;

typedef enum GravityCssWhiteSpace {
    GRAVITY_WHITE_SPACE_NORMAL = 0,
    GRAVITY_WHITE_SPACE_NOWRAP,
    GRAVITY_WHITE_SPACE_PRE,
    GRAVITY_WHITE_SPACE_PRE_WRAP,
    GRAVITY_WHITE_SPACE_PRE_LINE
} GravityCssWhiteSpace;

typedef enum GravityCssVisibility {
    GRAVITY_VISIBILITY_VISIBLE = 0,
    GRAVITY_VISIBILITY_HIDDEN,
    GRAVITY_VISIBILITY_COLLAPSE
} GravityCssVisibility;

typedef enum GravityCssBorderStyle {
    GRAVITY_BORDER_NONE = 0,
    GRAVITY_BORDER_SOLID,
    GRAVITY_BORDER_DASHED,
    GRAVITY_BORDER_DOTTED,
    GRAVITY_BORDER_DOUBLE
} GravityCssBorderStyle;

typedef enum GravityCssDirection {
    GRAVITY_DIRECTION_LTR = 0,
    GRAVITY_DIRECTION_RTL
} GravityCssDirection;

typedef enum GravityCssTableLayout {
    GRAVITY_TABLE_LAYOUT_AUTO = 0,
    GRAVITY_TABLE_LAYOUT_FIXED
} GravityCssTableLayout;

typedef enum GravityCssBorderCollapse {
    GRAVITY_BORDER_COLLAPSE_SEPARATE = 0,
    GRAVITY_BORDER_COLLAPSE_COLLAPSE
} GravityCssBorderCollapse;

typedef enum GravityNodeInteractionBits {
    GRAVITY_STATE_NONE = 0,
    GRAVITY_STATE_HOVER = 1 << 0,
    GRAVITY_STATE_FOCUS = 1 << 1,
    GRAVITY_STATE_ACTIVE = 1 << 2,
    GRAVITY_STATE_FOCUS_VISIBLE = 1 << 3,
    GRAVITY_STATE_CHECKED = 1 << 4
} GravityNodeInteractionBits;

typedef struct GravityNodeInteractionState {
    GravityNodeId node;
    uint32_t state_bits;
} GravityNodeInteractionState;

typedef enum GravityCssLengthUnit {
    GRAVITY_LEN_NONE = 0,
    GRAVITY_LEN_AUTO,
    GRAVITY_LEN_PX,
    GRAVITY_LEN_PERCENT,
    GRAVITY_LEN_EM,
    GRAVITY_LEN_REM,
    GRAVITY_LEN_VW,
    GRAVITY_LEN_VH,
    GRAVITY_LEN_VMIN,
    GRAVITY_LEN_VMAX,
    GRAVITY_LEN_FR,
    GRAVITY_LEN_MIN_CONTENT,
    GRAVITY_LEN_MAX_CONTENT,
    GRAVITY_LEN_CALC
} GravityCssLengthUnit;

typedef struct GravityCssLength {
    GravityCssLengthUnit unit;
    float value;
    float percent;
} GravityCssLength;

typedef struct GravityCssEdges {
    GravityCssLength top;
    GravityCssLength right;
    GravityCssLength bottom;
    GravityCssLength left;
} GravityCssEdges;

typedef struct GravityCssCornerRadii {
    float top_left;
    float top_right;
    float bottom_right;
    float bottom_left;
} GravityCssCornerRadii;

typedef struct GravityCssColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} GravityCssColor;

typedef struct GravityCssBoxShadow {
    bool has_shadow;
    float offset_x_px;
    float offset_y_px;
    float blur_px;
    float spread_px;
    GravityCssColor color;
} GravityCssBoxShadow;

typedef struct GravityCssTransform2D {
    bool has_transform;
    float a;
    float b;
    float c;
    float d;
    float tx;
    float ty;
} GravityCssTransform2D;

typedef struct GravityCssGradientStop {
    GravityCssColor color;
    float position; /* [0.0, 1.0] */
} GravityCssGradientStop;

typedef struct GravityCssGradient {
    bool has_gradient;
    float angle_deg;
    uint8_t stop_count;
    GravityCssGradientStop stops[GRAVITY_CSS_MAX_GRADIENT_STOPS];
} GravityCssGradient;

typedef struct GravityCssSpecificity {
    uint16_t a;
    uint16_t b;
    uint16_t c;
} GravityCssSpecificity;

typedef struct GravityCssGridTrack {
    GravityCssLength min_size;
    GravityCssLength max_size;
    bool is_minmax;
} GravityCssGridTrack;

typedef struct GravityComputedStyle {
    GravityCssDisplay display;
    GravityCssPosition position;
    GravityCssBoxSizing box_sizing;
    GravityCssFloat float_mode;
    GravityCssClear clear_mode;
    GravityCssOverflow overflow_x;
    GravityCssOverflow overflow_y;
    GravityCssVisibility visibility;

    GravityCssLength width;
    GravityCssLength height;
    GravityCssLength min_width;
    GravityCssLength max_width;
    GravityCssLength min_height;
    GravityCssLength max_height;

    GravityCssEdges margin;
    GravityCssEdges padding;
    GravityCssEdges border_width;
    GravityCssEdges inset;
    GravityCssCornerRadii border_radius;

    GravityCssColor color;
    GravityCssColor background_color;
    GravityCssColor border_top_color;
    GravityCssColor border_right_color;
    GravityCssColor border_bottom_color;
    GravityCssColor border_left_color;
    GravityCssBorderStyle border_style[4]; /* top, right, bottom, left */
    GravityCssGradient background_gradient;
    GravityCssBoxShadow box_shadow;
    GravityCssTransform2D transform;
    GravityCssDirection direction;
    GravityCssTableLayout table_layout;
    GravityCssBorderCollapse border_collapse;
    float border_spacing_x_px;
    float border_spacing_y_px;
    bool grid_auto_flow_dense;
    char animation_name[GRAVITY_CSS_ANIM_NAME_MAX];
    float animation_duration_sec;
    float animation_iteration_count;

    float opacity;
    float font_size_px;
    float line_height_px;
    uint16_t font_weight;
    GravityCssTextAlign text_align;
    GravityCssWhiteSpace white_space;

    int32_t z_index;
    bool has_z_index;

    GravityCssFlexDirection flex_direction;
    GravityCssFlexWrap flex_wrap;
    GravityCssAlign justify_content;
    GravityCssAlign align_items;
    GravityCssAlign align_content;
    GravityCssAlign align_self;
    bool has_align_self;
    float flex_grow;
    float flex_shrink;
    GravityCssLength flex_basis;
    int32_t order;

    GravityCssLength row_gap;
    GravityCssLength column_gap;

    int32_t grid_col_start;
    int32_t grid_col_end;
    int32_t grid_row_start;
    int32_t grid_row_end;
    uint32_t grid_cols_offset;
    uint32_t grid_cols_count;
    uint32_t grid_rows_offset;
    uint32_t grid_rows_count;
} GravityComputedStyle;

typedef struct GravityCssCalcContext {
    float viewport_width_px;
    float viewport_height_px;
    float root_font_px;
    float font_px;
    float percentage_basis_px;
} GravityCssCalcContext;

typedef struct GravityCssResolveOptions {
    float viewport_width_px;
    float viewport_height_px;
    float root_font_px;
    bool prefers_dark_color_scheme;
    bool apply_ua_stylesheet;
    size_t max_selector_depth;
    size_t max_var_expansions;
    const GravityNodeInteractionState* interaction_states;
    size_t interaction_state_count;
    float animation_time_sec;
} GravityCssResolveOptions;

typedef struct GravityCssStylesheet GravityCssStylesheet;
typedef struct GravityCssSelectorList GravityCssSelectorList;
typedef struct GravityStyleTree GravityStyleTree;

GravityCssResolveOptions gravity_css_default_resolve_options(void);
GravityComputedStyle gravity_css_initial_computed_style(float root_font_px);

uint64_t gravity_css_specificity_pack(GravityCssSpecificity spec);

GravityStatus gravity_css_parse_stylesheet(const char* css,
                                           size_t len,
                                           GravityCssOrigin origin,
                                           const GravityAllocator* allocator,
                                           GravityCssStylesheet** out_sheet);
void gravity_css_stylesheet_destroy(GravityCssStylesheet* sheet);
size_t gravity_css_stylesheet_rule_count(const GravityCssStylesheet* sheet);
size_t gravity_css_stylesheet_import_count(const GravityCssStylesheet* sheet);
GravityStrSpan gravity_css_stylesheet_import_at(const GravityCssStylesheet* sheet, size_t index);

GravityStatus gravity_css_parse_selector(const char* selector_text,
                                         size_t len,
                                         const GravityAllocator* allocator,
                                         GravityCssSelectorList** out_selector);
void gravity_css_selector_destroy(GravityCssSelectorList* selector);
GravityCssSpecificity gravity_css_selector_specificity(const GravityCssSelectorList* selector);
bool gravity_css_selector_matches(const GravityCssSelectorList* selector,
                                  const GravityDocument* doc,
                                  GravityNodeId element);
GravityNodeId gravity_css_query_selector(const GravityCssSelectorList* selector,
                                         const GravityDocument* doc,
                                         GravityNodeId root);
GravityStatus gravity_css_query_selector_all(const GravityCssSelectorList* selector,
                                             const GravityDocument* doc,
                                             GravityNodeId root,
                                             const GravityAllocator* allocator,
                                             GravityNodeId** out_nodes,
                                             size_t* out_count);
void gravity_css_node_list_free(const GravityAllocator* allocator, GravityNodeId* nodes);

GravityStatus gravity_css_resolve_styles(const GravityDocument* doc,
                                         const GravityCssStylesheet* const* sheets,
                                         size_t sheet_count,
                                         const GravityCssResolveOptions* options,
                                         const GravityAllocator* allocator,
                                         GravityStyleTree** out_styles);
GravityStatus gravity_css_resolve_document_styles(const GravityDocument* doc,
                                                  const GravityCssStylesheet* const* extra_sheets,
                                                  size_t extra_sheet_count,
                                                  const GravityCssResolveOptions* options,
                                                  const GravityAllocator* allocator,
                                                  GravityStyleTree** out_styles);
void gravity_css_style_tree_destroy(GravityStyleTree* tree);
const GravityComputedStyle* gravity_css_style_for_node(const GravityStyleTree* tree,
                                                       GravityNodeId node);
const GravityCssGridTrack* gravity_css_grid_cols_for_node(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          size_t* out_count);
const GravityCssGridTrack* gravity_css_grid_rows_for_node(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          size_t* out_count);
const GravityComputedStyle* gravity_css_before_style_for_node(const GravityStyleTree* tree,
                                                              GravityNodeId node,
                                                              GravityStrSpan* out_content);
const GravityComputedStyle* gravity_css_after_style_for_node(const GravityStyleTree* tree,
                                                             GravityNodeId node,
                                                             GravityStrSpan* out_content);
GravityStatus gravity_css_tick_animations(const GravityDocument* doc,
                                          const GravityCssStylesheet* const* extra_sheets,
                                          size_t extra_sheet_count,
                                          float time_sec,
                                          const GravityCssResolveOptions* options,
                                          const GravityAllocator* allocator,
                                          GravityStyleTree** out_styles);

bool gravity_css_parse_color(const char* text, size_t len, GravityCssColor* out_color);
GravityStatus gravity_css_calc_eval(const char* expr,
                                    size_t len,
                                    const GravityCssCalcContext* ctx,
                                    GravityCssLength* out_result);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CSS_CSS_H */
