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
    GRAVITY_DISPLAY_NONE,
    GRAVITY_DISPLAY_TABLE_HEADER_GROUP,
    GRAVITY_DISPLAY_TABLE_ROW_GROUP,
    GRAVITY_DISPLAY_TABLE_FOOTER_GROUP,
    GRAVITY_DISPLAY_TABLE_CAPTION,
    GRAVITY_DISPLAY_INLINE_TABLE,
    GRAVITY_DISPLAY_CONTENTS,
    GRAVITY_DISPLAY_FLOW_ROOT,
    GRAVITY_DISPLAY_TABLE_COLUMN,
    GRAVITY_DISPLAY_TABLE_COLUMN_GROUP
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
    GRAVITY_OVERFLOW_AUTO,
    GRAVITY_OVERFLOW_CLIP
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
    GRAVITY_FLEX_WRAP_REVERSE,
    GRAVITY_FLEX_WRAP_BALANCE,
    GRAVITY_FLEX_WRAP_REVERSE_BALANCE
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
    GRAVITY_BORDER_DOUBLE,
    GRAVITY_BORDER_HIDDEN,
    GRAVITY_BORDER_GROOVE,
    GRAVITY_BORDER_RIDGE,
    GRAVITY_BORDER_INSET,
    GRAVITY_BORDER_OUTSET,
    GRAVITY_BORDER_AUTO
} GravityCssBorderStyle;

typedef enum GravityCssDirection {
    GRAVITY_DIRECTION_LTR = 0,
    GRAVITY_DIRECTION_RTL
} GravityCssDirection;

typedef enum GravityCssTableLayout {
    GRAVITY_TABLE_LAYOUT_AUTO = 0,
    GRAVITY_TABLE_LAYOUT_FIXED
} GravityCssTableLayout;

typedef enum GravityCssWritingMode {
    GRAVITY_WM_HORIZONTAL_TB = 0,
    GRAVITY_WM_VERTICAL_RL,
    GRAVITY_WM_VERTICAL_LR,
    GRAVITY_WM_SIDEWAYS_RL,
    GRAVITY_WM_SIDEWAYS_LR
} GravityCssWritingMode;

typedef enum GravityCssContainerType {
    GRAVITY_CONTAINER_NONE = 0,
    GRAVITY_CONTAINER_INLINE_SIZE = 1 << 0,
    GRAVITY_CONTAINER_SIZE = 1 << 1,
    GRAVITY_CONTAINER_NORMAL = 1 << 2
} GravityCssContainerType;

typedef enum GravityCssContainFlags {
    GRAVITY_CONTAIN_NONE = 0,
    GRAVITY_CONTAIN_LAYOUT = 1 << 0,
    GRAVITY_CONTAIN_PAINT = 1 << 1,
    GRAVITY_CONTAIN_SIZE = 1 << 2,
    GRAVITY_CONTAIN_STYLE = 1 << 3,
    GRAVITY_CONTAIN_INLINE_SIZE = 1 << 4
} GravityCssContainFlags;

typedef enum GravityCssTextWrap {
    GRAVITY_TEXT_WRAP_WRAP = 0,
    GRAVITY_TEXT_WRAP_NOWRAP,
    GRAVITY_TEXT_WRAP_BALANCE,
    GRAVITY_TEXT_WRAP_PRETTY,
    GRAVITY_TEXT_WRAP_STABLE
} GravityCssTextWrap;

typedef enum GravityCssTextOrientation {
    GRAVITY_TEXT_ORIENT_MIXED = 0,
    GRAVITY_TEXT_ORIENT_UPRIGHT,
    GRAVITY_TEXT_ORIENT_SIDEWAYS
} GravityCssTextOrientation;

typedef enum GravityCssTextTransform {
    GRAVITY_TEXT_TRANSFORM_NONE = 0,
    GRAVITY_TEXT_TRANSFORM_CAPITALIZE = 1,
    GRAVITY_TEXT_TRANSFORM_UPPERCASE = 2,
    GRAVITY_TEXT_TRANSFORM_LOWERCASE = 3,
    GRAVITY_TEXT_TRANSFORM_FULL_WIDTH = 4,
    GRAVITY_TEXT_TRANSFORM_FULL_SIZE_KANA = 5
} GravityCssTextTransform;

typedef enum GravityCssInterpolateSize {
    GRAVITY_INTERPOLATE_SIZE_NUMERIC_ONLY = 0,
    GRAVITY_INTERPOLATE_SIZE_ALLOW_KEYWORDS = 1
} GravityCssInterpolateSize;

typedef enum GravityCssScrollSnapAxis {
    GRAVITY_SCROLL_SNAP_AXIS_NONE = 0,
    GRAVITY_SCROLL_SNAP_AXIS_X = 1 << 0,
    GRAVITY_SCROLL_SNAP_AXIS_Y = 1 << 1
} GravityCssScrollSnapAxis;

typedef enum GravityCssScrollSnapStrictness {
    GRAVITY_SCROLL_SNAP_STRICT_NONE = 0,
    GRAVITY_SCROLL_SNAP_STRICT_PROXIMITY = 1,
    GRAVITY_SCROLL_SNAP_STRICT_MANDATORY = 2
} GravityCssScrollSnapStrictness;

typedef enum GravityCssScrollSnapAlign {
    GRAVITY_SCROLL_SNAP_ALIGN_NONE = 0,
    GRAVITY_SCROLL_SNAP_ALIGN_START = 1,
    GRAVITY_SCROLL_SNAP_ALIGN_CENTER = 2,
    GRAVITY_SCROLL_SNAP_ALIGN_END = 3
} GravityCssScrollSnapAlign;

typedef enum GravityCssCalcSizeSlot {
    GRAVITY_CALCSIZE_SLOT_WIDTH = 0,
    GRAVITY_CALCSIZE_SLOT_HEIGHT = 1,
    GRAVITY_CALCSIZE_SLOT_MIN_WIDTH = 2,
    GRAVITY_CALCSIZE_SLOT_MAX_WIDTH = 3,
    GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT = 4,
    GRAVITY_CALCSIZE_SLOT_MAX_HEIGHT = 5,
    GRAVITY_CALCSIZE_SLOT_FLEX_BASIS = 6,
    GRAVITY_CALCSIZE_SLOT_COUNT = 7
} GravityCssCalcSizeSlot;

typedef enum GravityCssAnchorEdge {
    GRAVITY_ANCHOR_EDGE_NONE = 0,
    GRAVITY_ANCHOR_TOP,
    GRAVITY_ANCHOR_RIGHT,
    GRAVITY_ANCHOR_BOTTOM,
    GRAVITY_ANCHOR_LEFT,
    GRAVITY_ANCHOR_START,
    GRAVITY_ANCHOR_END,
    GRAVITY_ANCHOR_CENTER,
    GRAVITY_ANCHOR_INSIDE,
    GRAVITY_ANCHOR_OUTSIDE,
    GRAVITY_ANCHOR_SIZE_WIDTH,
    GRAVITY_ANCHOR_SIZE_HEIGHT,
    GRAVITY_ANCHOR_SIZE_BLOCK,
    GRAVITY_ANCHOR_SIZE_INLINE
} GravityCssAnchorEdge;

typedef struct GravityCssAnchorSpec {
    bool has_anchor;
    char target_name[GRAVITY_CSS_ANCHOR_NAME_MAX];
    GravityCssAnchorEdge edge;
    float fallback_px;
    float ratio;
} GravityCssAnchorSpec;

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
    GRAVITY_STATE_CHECKED = 1 << 4,
    GRAVITY_STATE_LINK = 1 << 5,
    GRAVITY_STATE_VISITED = 1 << 6,
    GRAVITY_STATE_DISABLED = 1 << 7,
    GRAVITY_STATE_INVALID = 1 << 8,
    GRAVITY_STATE_READ_ONLY = 1 << 9,
    GRAVITY_STATE_REQUIRED = 1 << 10,
    GRAVITY_STATE_OPTIONAL = 1 << 11,
    GRAVITY_STATE_INDETERMINATE = 1 << 12,
    GRAVITY_STATE_USER_INTERACTED = 1 << 13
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
    GRAVITY_LEN_FIT_CONTENT,
    GRAVITY_LEN_STRETCH,
    GRAVITY_LEN_CALC
} GravityCssLengthUnit;

typedef struct GravityCssLength {
    GravityCssLengthUnit unit;
    float value;
    float percent;
} GravityCssLength;

typedef struct GravityCssPageRuleInfo {
    bool has_page_rule;
    bool has_size;
    bool has_margins;
    GravityCssLength margin_top;
    GravityCssLength margin_right;
    GravityCssLength margin_bottom;
    GravityCssLength margin_left;
    float width_px;
    float height_px;
} GravityCssPageRuleInfo;

typedef struct GravityCssContainerSizeEntry {
    GravityNodeId container_node;
    float width_px;
    float height_px;
    bool vertical_writing_mode;
} GravityCssContainerSizeEntry;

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
    float position; /* [0.0, 1.0] when !is_length_px; px distance when is_length_px */
    bool is_length_px;
    bool has_position;
    float offset_px; /* additional px offset resolved with tile gradient length (CSS Images 4 calc) */
} GravityCssGradientStop;

/* CSS Color 4 §12 / CSS Images 4 §3: gradient color interpolation space & polar hue method */
typedef enum GravityCssColorInterpolationSpace {
    GRAVITY_COLOR_SPACE_SRGB = 0,
    GRAVITY_COLOR_SPACE_SRGB_LINEAR = 1,
    GRAVITY_COLOR_SPACE_OKLAB = 2,
    GRAVITY_COLOR_SPACE_OKLCH = 3,
    GRAVITY_COLOR_SPACE_LAB = 4,
    GRAVITY_COLOR_SPACE_LCH = 5,
    GRAVITY_COLOR_SPACE_HSL = 6,
    GRAVITY_COLOR_SPACE_HWB = 7,
    GRAVITY_COLOR_SPACE_DISPLAY_P3 = 8,
    GRAVITY_COLOR_SPACE_A98_RGB = 9,
    GRAVITY_COLOR_SPACE_PROPHOTO_RGB = 10,
    GRAVITY_COLOR_SPACE_REC2020 = 11,
    GRAVITY_COLOR_SPACE_XYZ_D50 = 12,
    GRAVITY_COLOR_SPACE_XYZ_D65 = 13
} GravityCssColorInterpolationSpace;

typedef enum GravityCssHueInterpolation {
    GRAVITY_HUE_INTERP_SHORTER = 0,
    GRAVITY_HUE_INTERP_LONGER = 1,
    GRAVITY_HUE_INTERP_INCREASING = 2,
    GRAVITY_HUE_INTERP_DECREASING = 3
} GravityCssHueInterpolation;

typedef struct GravityCssGradient {
    bool has_gradient;
    bool srgb_linear; /* CSS Images 4: "in srgb-linear" color interpolation method */
    float angle_deg;
    uint8_t stop_count;
    GravityCssGradientStop stops[GRAVITY_CSS_MAX_GRADIENT_STOPS];
    /* Wave 0 ABI slots (Track 1A): CSS Color 4/5 & Images 4 interpolation method (0 = sRGB / shorter). */
    GravityCssColorInterpolationSpace color_space;
    GravityCssHueInterpolation hue_interpolation;
} GravityCssGradient;

typedef enum GravityCssGradientKind {
    GRAVITY_GRADIENT_LINEAR = 0,
    GRAVITY_GRADIENT_RADIAL,
    GRAVITY_GRADIENT_CONIC
} GravityCssGradientKind;

typedef enum GravityCssBlendMode {
    GRAVITY_BLEND_NORMAL = 0,
    GRAVITY_BLEND_MULTIPLY,
    GRAVITY_BLEND_SCREEN,
    GRAVITY_BLEND_OVERLAY,
    GRAVITY_BLEND_DARKEN,
    GRAVITY_BLEND_LIGHTEN,
    GRAVITY_BLEND_COLOR_DODGE,
    GRAVITY_BLEND_COLOR_BURN,
    GRAVITY_BLEND_HARD_LIGHT,
    GRAVITY_BLEND_SOFT_LIGHT,
    GRAVITY_BLEND_DIFFERENCE,
    GRAVITY_BLEND_EXCLUSION
} GravityCssBlendMode;

typedef enum GravityCssClipPathKind {
    GRAVITY_CLIP_PATH_NONE = 0,
    GRAVITY_CLIP_PATH_CIRCLE,
    GRAVITY_CLIP_PATH_ELLIPSE,
    GRAVITY_CLIP_PATH_INSET,
    GRAVITY_CLIP_PATH_POLYGON,
    GRAVITY_CLIP_PATH_PATH,
    GRAVITY_CLIP_PATH_BOX_ONLY
} GravityCssClipPathKind;

typedef enum GravityCssBgRepeat {
    GRAVITY_BG_REPEAT = 0,
    GRAVITY_BG_NO_REPEAT,
    GRAVITY_BG_REPEAT_X,
    GRAVITY_BG_REPEAT_Y,
    GRAVITY_BG_REPEAT_ROUND,
    GRAVITY_BG_REPEAT_SPACE
} GravityCssBgRepeat;

/* CSS Backgrounds 3 §3.4: independent per-axis repeat keyword (0 = derive from legacy GravityCssBgRepeat). */
typedef enum GravityCssBgRepeatAxis {
    GRAVITY_BG_REPEAT_AXIS_INHERIT = 0,
    GRAVITY_BG_REPEAT_AXIS_REPEAT = 1,
    GRAVITY_BG_REPEAT_AXIS_NO_REPEAT = 2,
    GRAVITY_BG_REPEAT_AXIS_ROUND = 3,
    GRAVITY_BG_REPEAT_AXIS_SPACE = 4
} GravityCssBgRepeatAxis;

/* CSS Backgrounds 3 §3.7/§3.8, Backgrounds 4 & CSS Masking 1 §5.1/§7.6 geometry/clip box areas. */
typedef enum GravityCssBoxArea {
    GRAVITY_BOX_AREA_BORDER_BOX = 0,
    GRAVITY_BOX_AREA_PADDING_BOX = 1,
    GRAVITY_BOX_AREA_CONTENT_BOX = 2,
    GRAVITY_BOX_AREA_TEXT = 3,
    GRAVITY_BOX_AREA_FILL_BOX = 4,
    GRAVITY_BOX_AREA_STROKE_BOX = 5,
    GRAVITY_BOX_AREA_VIEW_BOX = 6,
    GRAVITY_BOX_AREA_NO_CLIP = 7
} GravityCssBoxArea;

typedef enum GravityCssBgSizeKind {
    GRAVITY_BG_SIZE_AUTO = 0,
    GRAVITY_BG_SIZE_COVER,
    GRAVITY_BG_SIZE_CONTAIN,
    GRAVITY_BG_SIZE_EXPLICIT
} GravityCssBgSizeKind;

typedef struct GravityCssClipPath {
    GravityCssClipPathKind kind;
    float params[4];
    float inset_radius;
    uint8_t point_count;
    float poly_xy[GRAVITY_CSS_MAX_CLIP_POINTS * 2];
    /* Wave 0 ABI slots (Track 1A): CSS Masking 1 reference box, fill-rule, per-corner inset radii & path(). */
    GravityCssBoxArea reference_box;
    bool evenodd;
    float inset_radii[4]; /* top-left, top-right, bottom-right, bottom-left (0 -> inset_radius) */
    uint16_t path_point_count;
    float path_xy[GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS * 2];
    uint8_t path_subpath_count;
    uint16_t path_subpath_ends[GRAVITY_CSS_CLIP_PATH_MAX_SUBPATHS];
} GravityCssClipPath;

typedef struct GravityCssFilter {
    float blur_px;
    float brightness;
    float contrast;
    float grayscale;
    float opacity;
    bool has_drop_shadow;
    GravityCssBoxShadow drop_shadow;
} GravityCssFilter;

typedef struct GravityCssTransform3D {
    bool has_3d;
    float m[16];
    float perspective_px;
    /* Linear displacement per unit element border-box width / height (percentage translate) */
    float pct_w_col[4];
    float pct_h_col[4];
    bool has_pct_translate;
    /* Wave 0 ABI slots (Track 1A): CSS Transforms 2 preserve-3d, backface-visibility, perspective-origin & Z origin. */
    bool preserve_3d;
    bool backface_hidden;
    bool has_perspective_origin;
    bool perspective_origin_x_is_px;
    bool perspective_origin_y_is_px;
    float perspective_origin_x_pct;
    float perspective_origin_y_pct;
    float perspective_origin_x_px;
    float perspective_origin_y_px;
    float transform_origin_z_px;
    float child_perspective_px;
} GravityCssTransform3D;

typedef struct GravityCssBackgroundLayer {
    bool active;
    GravityCssGradient gradient;
    GravityCssGradientKind grad_kind;
    bool grad_repeating;
    float grad_cx_pct;
    float grad_cy_pct;
    float pos_x_pct;
    float pos_y_pct;
    float pos_x_px;
    float pos_y_px;
    GravityCssLength pos_x;
    GravityCssLength pos_y;
    bool pos_x_is_px;
    bool pos_y_is_px;
    float size_w_px;
    float size_h_px;
    GravityCssLength size_w;
    GravityCssLength size_h;
    GravityCssBgSizeKind size_kind;
    GravityCssBgRepeat repeat;
    /* Wave 0 ABI slots (Track 1A): per-layer clip/origin & 2-axis repeat (CSS Backgrounds 3). */
    bool has_clip;
    GravityCssBoxArea clip;
    bool has_origin;
    GravityCssBoxArea origin;
    GravityCssBgRepeatAxis repeat_x;
    GravityCssBgRepeatAxis repeat_y;
} GravityCssBackgroundLayer;

typedef struct GravityCssTextShadow {
    bool has_shadow;
    float offset_x_px;
    float offset_y_px;
    float blur_px;
    GravityCssColor color;
} GravityCssTextShadow;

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

typedef struct GravityCssAutoRepeat {
    uint8_t mode;         /* 0=none, 1=auto-fill, 2=auto-fit */
    uint8_t count;        /* number of tracks in pattern (<= GRAVITY_CSS_MAX_AUTO_REPEAT_TRACKS) */
    uint8_t insert_index; /* explicit track index where repeat(...) expands */
    GravityCssGridTrack tracks[GRAVITY_CSS_MAX_AUTO_REPEAT_TRACKS];
} GravityCssAutoRepeat;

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
    uint8_t vertical_writing_mode;
    uint8_t text_orientation_upright;
    uint32_t sibling_index;
    uint32_t sibling_count;
    float container_width_px;
    float container_height_px;
    float zoom_scale;
} GravityCssCalcContext;

typedef float (*GravityCssMeasureChFn)(float font_size_px,
                                       uint16_t font_weight,
                                       const char* font_family,
                                       void* user_ctx);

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
    GravityStrSpan target_fragment;
    bool prefers_reduced_motion;
    GravityCssMeasureChFn measure_ch_px;
    void* measure_ch_user_ctx;
    GravityStrSpan base_url;
    const GravityStrSpan* loaded_font_families;
    const float* loaded_font_ch_ratios; /* '0' advance / font-size; <= 0 when unavailable */
    const float* loaded_font_lh_ratios; /* (ascent + descent) / font-size; <= 0 when unavailable */
    size_t loaded_font_count;
    /* Optional CSS Inline 3 §2.2 normal line-height callback (shares measure_ch_user_ctx). */
    GravityCssMeasureChFn measure_normal_lh_px;
    /* Optional OpenType OS/2 sxHeight (ex) & sCapHeight (cap) callbacks (share measure_ch_user_ctx). */
    GravityCssMeasureChFn measure_ex_px;
    GravityCssMeasureChFn measure_cap_px;
} GravityCssResolveOptions;

typedef enum GravityCssTextDecorationLine {
    GRAVITY_TEXT_DEC_NONE = 0,
    GRAVITY_TEXT_DEC_UNDERLINE = 1 << 0,
    GRAVITY_TEXT_DEC_OVERLINE = 1 << 1,
    GRAVITY_TEXT_DEC_LINE_THROUGH = 1 << 2
} GravityCssTextDecorationLine;

typedef enum GravityCssTextOverflow {
    GRAVITY_TEXT_OVERFLOW_CLIP = 0,
    GRAVITY_TEXT_OVERFLOW_ELLIPSIS
} GravityCssTextOverflow;

typedef enum GravityCssListStyleType {
    GRAVITY_LIST_DISC = 0,
    GRAVITY_LIST_NONE,
    GRAVITY_LIST_CIRCLE,
    GRAVITY_LIST_SQUARE,
    GRAVITY_LIST_DECIMAL,
    GRAVITY_LIST_LOWER_ALPHA,
    GRAVITY_LIST_UPPER_ALPHA,
    GRAVITY_LIST_LOWER_ROMAN,
    GRAVITY_LIST_UPPER_ROMAN
} GravityCssListStyleType;

typedef struct GravityCssFontFaceRule {
    char font_family[GRAVITY_CSS_FONT_FAMILY_MAX];
    char src_url[GRAVITY_CSS_URL_MAX];
    char integrity[GRAVITY_CSS_FONT_FAMILY_MAX];
    uint16_t font_weight;
    uint8_t credentials_mode; /* GravityCredentialsMode: 1=same-origin(anonymous), 2=include(use-credentials) */
    bool italic;
    bool has_src;
    char unicode_range[GRAVITY_CSS_FONT_FAMILY_MAX]; /* CSS Fonts 4 §4.5 unicode-range descriptor */
} GravityCssFontFaceRule;

typedef enum GravityCssAlignSpecFlags {
    GRAVITY_ALIGN_FLAG_NONE = 0,
    GRAVITY_ALIGN_FLAG_SELF_DIR = 1 << 0,
    GRAVITY_ALIGN_FLAG_PHYSICAL_LR = 1 << 1,
    GRAVITY_ALIGN_FLAG_LAST_BASELINE = 1 << 2,
    GRAVITY_ALIGN_FLAG_NORMAL = 1 << 3,
    GRAVITY_ALIGN_FLAG_LOGICAL_START_END = 1 << 4,
    GRAVITY_ALIGN_FLAG_SAFE = 1 << 5,
    GRAVITY_ALIGN_FLAG_ANCHOR_CENTER = 1 << 6,
    GRAVITY_ALIGN_FLAG_UNSAFE = 1 << 7
} GravityCssAlignSpecFlags;

typedef enum GravityCssPositionTryOrder {
    GRAVITY_POS_TRY_ORDER_NORMAL = 0,
    GRAVITY_POS_TRY_ORDER_MOST_WIDTH = 1,
    GRAVITY_POS_TRY_ORDER_MOST_HEIGHT = 2,
    GRAVITY_POS_TRY_ORDER_MOST_BLOCK_SIZE = 3,
    GRAVITY_POS_TRY_ORDER_MOST_INLINE_SIZE = 4
} GravityCssPositionTryOrder;

typedef struct GravityCssPositionAreaTracks {
    bool active;
    uint8_t x0;
    uint8_t x1;
    uint8_t y0;
    uint8_t y1;
} GravityCssPositionAreaTracks;

typedef struct GravityCssPositionTryCandidate {
    GravityCssEdges inset;
    GravityCssEdges margin;
    GravityCssLength width;
    GravityCssLength height;
    GravityCssLength min_width;
    GravityCssLength max_width;
    GravityCssLength min_height;
    GravityCssLength max_height;
    bool has_align_self;
    GravityCssAlign align_self;
    uint8_t align_self_flags;
    bool has_justify_self;
    GravityCssAlign justify_self;
    uint8_t justify_self_flags;
    char position_anchor[GRAVITY_CSS_ANCHOR_NAME_MAX];
    GravityCssAnchorSpec anchor_insets[4];
    GravityCssAnchorSpec anchor_sizes[2];
    GravityCssPositionAreaTracks area;
} GravityCssPositionTryCandidate;

/* CSS Overflow 4 §2.3: scrollbar-gutter property */
typedef enum GravityCssScrollbarGutter {
    GRAVITY_SCROLLBAR_GUTTER_AUTO = 0,
    GRAVITY_SCROLLBAR_GUTTER_STABLE = 1,
    GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH = 2
} GravityCssScrollbarGutter;

/* CSS Backgrounds 3 §6.5: border-image-repeat keywords (0 = initial stretch). */
typedef enum GravityCssBorderImageRepeat {
    GRAVITY_BORDER_IMAGE_REPEAT_STRETCH = 0,
    GRAVITY_BORDER_IMAGE_REPEAT_REPEAT = 1,
    GRAVITY_BORDER_IMAGE_REPEAT_ROUND = 2,
    GRAVITY_BORDER_IMAGE_REPEAT_SPACE = 3
} GravityCssBorderImageRepeat;

/* CSS Backgrounds 3 §6: 9-slice border-image specification (zero-init = inactive). */
typedef struct GravityCssBorderImage {
    bool active;
    bool slice_fill;
    float slice[4];                  /* top, right, bottom, left */
    bool slice_is_pct[4];
    GravityCssLength width[4];       /* GRAVITY_LEN_NONE => unitless multiplier width_mult[i] */
    float width_mult[4];
    GravityCssLength outset[4];      /* GRAVITY_LEN_NONE => unitless multiplier outset_mult[i] */
    float outset_mult[4];
    GravityCssBorderImageRepeat repeat_x;
    GravityCssBorderImageRepeat repeat_y;
    GravityCssGradient gradient;     /* gradient source when border-image-source is a CSS gradient */
    bool has_source_url;
} GravityCssBorderImage;

/* CSS Masking 1 §7.4 / §7.9: mask-mode & mask-composite (0 = spec initial values). */
typedef enum GravityCssMaskMode {
    GRAVITY_MASK_MODE_MATCH_SOURCE = 0,
    GRAVITY_MASK_MODE_ALPHA = 1,
    GRAVITY_MASK_MODE_LUMINANCE = 2
} GravityCssMaskMode;

typedef enum GravityCssMaskComposite {
    GRAVITY_MASK_COMPOSITE_ADD = 0,
    GRAVITY_MASK_COMPOSITE_SUBTRACT = 1,
    GRAVITY_MASK_COMPOSITE_INTERSECT = 2,
    GRAVITY_MASK_COMPOSITE_EXCLUDE = 3
} GravityCssMaskComposite;

/* CSS Text 4 §4.1: white-space-collapse (0 = derive from legacy white-space shorthand). */
typedef enum GravityCssWhiteSpaceCollapse {
    GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND = 0,
    GRAVITY_WS_COLLAPSE_COLLAPSE = 1,
    GRAVITY_WS_COLLAPSE_PRESERVE = 2,
    GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS = 3,
    GRAVITY_WS_COLLAPSE_PRESERVE_SPACES = 4,
    GRAVITY_WS_COLLAPSE_BREAK_SPACES = 5
} GravityCssWhiteSpaceCollapse;

/* CSS Text 3 §5.2 / §5.4 / §5.5 / §7.2 / §9.2 text breaking & alignment properties. */
typedef enum GravityCssWordBreak {
    GRAVITY_WORD_BREAK_NORMAL = 0,
    GRAVITY_WORD_BREAK_BREAK_ALL = 1,
    GRAVITY_WORD_BREAK_KEEP_ALL = 2,
    GRAVITY_WORD_BREAK_BREAK_WORD = 3
} GravityCssWordBreak;

typedef enum GravityCssOverflowWrap {
    GRAVITY_OVERFLOW_WRAP_NORMAL = 0,
    GRAVITY_OVERFLOW_WRAP_BREAK_WORD = 1,
    GRAVITY_OVERFLOW_WRAP_ANYWHERE = 2
} GravityCssOverflowWrap;

typedef enum GravityCssHyphens {
    GRAVITY_HYPHENS_MANUAL = 0,
    GRAVITY_HYPHENS_NONE = 1,
    GRAVITY_HYPHENS_AUTO = 2
} GravityCssHyphens;

typedef enum GravityCssTextAlignLast {
    GRAVITY_TEXT_ALIGN_LAST_AUTO = 0,
    GRAVITY_TEXT_ALIGN_LAST_START = 1,
    GRAVITY_TEXT_ALIGN_LAST_END = 2,
    GRAVITY_TEXT_ALIGN_LAST_LEFT = 3,
    GRAVITY_TEXT_ALIGN_LAST_RIGHT = 4,
    GRAVITY_TEXT_ALIGN_LAST_CENTER = 5,
    GRAVITY_TEXT_ALIGN_LAST_JUSTIFY = 6
} GravityCssTextAlignLast;

typedef enum GravityCssHangingPunctuationFlags {
    GRAVITY_HANGING_PUNCT_NONE = 0,
    GRAVITY_HANGING_PUNCT_FIRST = 1 << 0,
    GRAVITY_HANGING_PUNCT_LAST = 1 << 1,
    GRAVITY_HANGING_PUNCT_ALLOW_END = 1 << 2,
    GRAVITY_HANGING_PUNCT_FORCE_END = 1 << 3
} GravityCssHangingPunctuationFlags;

/* CSS Contain 2 §4: content-visibility (0 = initial visible). */
typedef enum GravityCssContentVisibility {
    GRAVITY_CONTENT_VISIBILITY_VISIBLE = 0,
    GRAVITY_CONTENT_VISIBILITY_AUTO = 1,
    GRAVITY_CONTENT_VISIBILITY_HIDDEN = 2
} GravityCssContentVisibility;

/* CSS Basic UI 4 §7.1 / WHATWG Compat: appearance / -webkit-appearance (0 = auto). */
typedef enum GravityCssAppearance {
    GRAVITY_APPEARANCE_AUTO = 0,
    GRAVITY_APPEARANCE_NONE = 1
} GravityCssAppearance;

typedef struct GravityComputedStyleExt {
    GravityCssAlign justify_items;
    GravityCssAlign justify_self;
    bool has_justify_self;
    GravityCssOverflow overflow_x;
    GravityCssOverflow overflow_y;
    float aspect_ratio;
    bool has_aspect_ratio;
    float letter_spacing_px;
    float word_spacing_px;
    uint8_t text_decoration_line;
    GravityCssColor text_decoration_color;
    GravityCssTextOverflow text_overflow;
    GravityCssLength outline_width;
    GravityCssBorderStyle outline_style;
    GravityCssColor outline_color;
    float outline_offset_px;
    GravityCssListStyleType list_style_type;
    bool list_style_inside;
    bool grid_auto_flow_column;
    uint32_t grid_auto_cols_offset;
    uint32_t grid_auto_cols_count;
    uint32_t grid_auto_rows_offset;
    uint32_t grid_auto_rows_count;
    bool font_italic;
    char font_family[GRAVITY_CSS_FONT_FAMILY_MAX];
    bool has_calc_width;
    bool has_calc_height;
    bool has_explicit_min_width;
    bool has_explicit_min_height;
    bool grid_col_end_is_span;
    bool grid_row_end_is_span;
    GravityCssAutoRepeat grid_col_auto_repeat;
    GravityCssAutoRepeat grid_row_auto_repeat;
    bool grid_is_subgrid_cols;
    bool grid_is_subgrid_rows;
    bool unicode_bidi_override;

    GravityCssGradientKind gradient_kind;
    bool gradient_repeating;
    float gradient_cx_pct;
    float gradient_cy_pct;
    uint8_t extra_bg_layer_count;
    GravityCssBackgroundLayer bg_layers[GRAVITY_CSS_MAX_BG_LAYERS];
    uint8_t background_clip; /* 0=border-box, 1=padding-box, 2=content-box */
    bool box_shadow_inset;
    uint8_t extra_shadow_count;
    GravityCssBoxShadow extra_shadows[GRAVITY_CSS_MAX_SHADOWS];
    bool extra_shadows_inset[GRAVITY_CSS_MAX_SHADOWS];
    GravityCssBlendMode mix_blend_mode;
    bool isolate;
    GravityCssClipPath clip_path;
    GravityCssFilter filter;
    bool has_mask_gradient;
    GravityCssGradient mask_gradient;
    char mask_image_url[GRAVITY_CSS_URL_MAX];
    GravityCssTransform3D transform_3d;
    GravityCssTextShadow text_shadow;
    uint8_t align_items_flags;
    uint8_t align_self_flags;
    uint8_t justify_items_flags;
    uint8_t justify_self_flags;
    uint8_t justify_content_flags;
    uint8_t align_content_flags;
    bool was_inline_display;
    GravityCssLength text_indent;
    bool caption_side_bottom;
    bool empty_cells_hide;
    uint8_t vertical_align; /* 0=baseline, 1=top, 2=middle, 3=bottom */
    float line_height_number; /* > 0 when specified as unitless <number>, < 0 otherwise */
    GravityCssColor svg_fill;
    bool has_svg_fill;

    GravityCssWritingMode writing_mode;
    GravityCssContainerType container_type;
    char container_name[GRAVITY_CSS_CONTAINER_NAME_MAX];
    uint32_t column_count;
    GravityCssLength column_width;
    GravityCssLength column_gap;
    bool column_fill_auto;
    GravityCssBorderStyle column_rule_style;
    GravityCssColor column_rule_color;
    float column_rule_width_px;
    bool grid_rows_masonry;
    bool grid_cols_masonry;
    bool is_grid_lanes;
    GravityCssTextWrap text_wrap;
    GravityCssFilter backdrop_filter;
    char anchor_name[GRAVITY_CSS_ANCHOR_NAME_MAX];
    char position_anchor[GRAVITY_CSS_ANCHOR_NAME_MAX];
    GravityCssAnchorSpec anchor_insets[4]; /* top, right, bottom, left */
    uint8_t fit_tolerance_mode;            /* 0=normal, 1=infinite, 2=length */
    GravityCssLength fit_tolerance;
    GravityCssAnchorSpec anchor_sizes[2];  /* width, height */
    bool has_starting_style;
    GravityCssTextOrientation text_orientation;
    uint32_t flex_line_count;
    char content_url[GRAVITY_CSS_URL_MAX];
    char background_image_url[GRAVITY_CSS_URL_MAX];
    uint8_t contain_flags;
    bool flex_basis_content;
    bool has_scale;
    float scale_x;
    float scale_y;
    float scale_z;
    bool has_rotate;
    float rotate_angle_deg;
    float rotate_x;
    float rotate_y;
    float rotate_z;
    bool rotate_has_axis;
    bool has_transform_origin;
    float transform_origin_x_px;
    float transform_origin_x_pct;
    float transform_origin_y_px;
    float transform_origin_y_pct;
    uint8_t interpolate_size;
    bool has_transition_delay;
    float transition_delay_s;
    bool has_transition_duration;
    float transition_duration_s;
    char transition_property[GRAVITY_CSS_ANIM_NAME_MAX];
    char transition_timing_fn[GRAVITY_CSS_ANIM_NAME_MAX];
    bool transition_behavior_discrete;
    bool overlay_auto;
    float animation_delay_s;
    char animation_timing_fn[GRAVITY_CSS_ANIM_NAME_MAX];
    uint8_t calc_size_mask;
    uint8_t scroll_snap_axis;
    uint8_t scroll_snap_strictness;
    uint8_t scroll_snap_align_y;
    uint8_t scroll_snap_align_x;
    bool has_font_style_oblique;
    bool has_font_style_oblique_angle;
    float font_style_oblique_deg;
    uint8_t text_size_adjust_mode; /* 0 = auto, 1 = none, 2 = percentage */
    float text_size_adjust_pct;
    bool will_change_cb;
    bool has_filter_effect;
    uint8_t color_scheme_flags; /* bit 0: normal, bit 1: light, bit 2: dark */
    bool word_break_break_all;
    uint8_t flex_basis_fn_kind; /* 0 = none, 1 = fit-content(), 2 = stretch() */
    GravityCssLength flex_basis_fn_arg;
    GravityCssColor accent_color;
    bool has_accent_color;
    bool column_span_all;
    uint8_t break_flags; /* bit 0: break-inside avoid, bit 1: break-before column, bit 2: break-after column */
    GravityCssLength vertical_align_length; /* used when vertical_align == 6 (<length>|<percentage>) */
    float zoom;           /* specified CSS zoom factor (> 0, default 1.0F) */
    float effective_zoom; /* cumulative ancestor * own zoom (> 0, default 1.0F) */
    float loaded_font_ch_ratio; /* > 0 when matched a loaded @font-face */
    GravityCssLength contain_intrinsic_width;  /* CSS Sizing L4 contain-intrinsic-width (NONE = none) */
    GravityCssLength contain_intrinsic_height; /* CSS Sizing L4 contain-intrinsic-height (NONE = none) */
    uint32_t line_clamp; /* CSS Overflow 4 line-clamp / -webkit-line-clamp (0 = none) */
    GravityCssTextTransform text_transform; /* CSS Text 3 §2.1 text-transform */
    /* CSS Masking 1 §7 mask-size / mask-position / mask-repeat */
    GravityCssBgRepeat mask_repeat;
    GravityCssBgSizeKind mask_size_kind;
    float mask_pos_x_pct;
    float mask_pos_y_pct;
    float mask_pos_x_px;
    float mask_pos_y_px;
    bool mask_pos_x_is_px;
    bool mask_pos_y_is_px;
    GravityCssLength mask_size_w;
    GravityCssLength mask_size_h;
    /* CSS Overflow 4 §2.3: scrollbar-gutter (0=auto, 1=stable, 2=stable both-edges) */
    uint8_t scrollbar_gutter;

    /* Wave 0 ABI slots (Track 1A): border-image, background-origin, mask-mode/composite/clip/origin. */
    GravityCssBorderImage border_image;
    char border_image_url[GRAVITY_CSS_BORDER_IMAGE_URL_MAX];
    bool has_background_origin;
    GravityCssBoxArea background_origin;
    GravityCssMaskMode mask_mode;
    GravityCssMaskComposite mask_composite;
    bool has_mask_clip;
    GravityCssBoxArea mask_clip;
    bool has_mask_origin;
    GravityCssBoxArea mask_origin;

    /* Wave 0 ABI slots (Track 1B): CSS Text 3/4, Overflow 3 clip-margin & hanging punctuation. */
    GravityCssWhiteSpaceCollapse white_space_collapse;
    GravityCssWordBreak word_break;
    GravityCssOverflowWrap overflow_wrap;
    GravityCssHyphens hyphens;
    GravityCssTextAlignLast text_align_last;
    bool has_tab_size;
    bool tab_size_is_px;
    float tab_size_value;
    bool text_indent_hanging;
    bool text_indent_each_line;
    uint8_t hanging_punctuation_flags;
    bool has_overflow_clip_margin;
    float overflow_clip_margin_px;
    GravityCssBoxArea overflow_clip_margin_box;

    /* Wave 0 ABI slots (Track 1C): CSS Contain 2, Sizing 4, Anchor Positioning 1 & WHATWG Compat. */
    GravityCssContentVisibility content_visibility;
    bool aspect_ratio_auto;
    bool anchor_scope_all;
    char anchor_scope[GRAVITY_CSS_ANCHOR_NAME_MAX];
    bool has_text_fill_color;
    GravityCssColor text_fill_color;
    float text_stroke_width_px;
    bool has_text_stroke_color;
    GravityCssColor text_stroke_color;
    GravityCssAppearance appearance;
    bool display_run_in;
} GravityComputedStyleExt;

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
/* CSS Cascade 6 §2.5.1: binds prelude-less `@scope` rules of `sheet` to `owner_parent` (the parent
 * element of the stylesheet's owner node). No-op for GRAVITY_NODE_INVALID. */
void gravity_css_stylesheet_set_implicit_scope_root(GravityCssStylesheet* sheet,
                                                    GravityNodeId owner_parent);
void gravity_css_stylesheet_set_base_url(GravityCssStylesheet* sheet,
                                         const char* base_url_utf8,
                                         size_t base_url_len);
bool gravity_css_stylesheet_is_keyframes_only(const GravityCssStylesheet* sheet);
bool gravity_css_stylesheet_try_append_keyframes(GravityCssStylesheet* sheet,
                                                 const char* tail_utf8,
                                                 size_t tail_len);
size_t gravity_css_stylesheet_rule_count(const GravityCssStylesheet* sheet);
size_t gravity_css_stylesheet_import_count(const GravityCssStylesheet* sheet);
GravityStrSpan gravity_css_stylesheet_import_at(const GravityCssStylesheet* sheet, size_t index);
bool gravity_css_stylesheet_import_matches(const GravityCssStylesheet* sheet,
                                           size_t index,
                                           const GravityCssResolveOptions* options);
bool gravity_css_stylesheet_import_has_scope(const GravityCssStylesheet* sheet, size_t index);
GravityCssStylesheet* gravity_css_stylesheet_clone_with_import_scope(
    const GravityCssStylesheet* imported_sheet,
    const GravityCssStylesheet* importer_sheet,
    size_t import_index,
    GravityNodeId implicit_root_node,
    const GravityAllocator* alloc);
bool gravity_css_eval_media_query(const char* media,
                                  size_t len,
                                  const GravityCssResolveOptions* options);

GravityStatus gravity_css_parse_selector(const char* selector_text,
                                         size_t len,
                                         const GravityAllocator* allocator,
                                         GravityCssSelectorList** out_selector);
GravityStatus gravity_css_canonicalize_selector(const char* selector_text,
                                                size_t len,
                                                char* out_buf,
                                                size_t out_cap,
                                                size_t* out_len);
GravityStatus gravity_css_canonicalize_selector_ex(const char* selector_text,
                                                   size_t len,
                                                   bool allow_relative,
                                                   char* out_buf,
                                                   size_t out_cap,
                                                   size_t* out_len);
void gravity_css_selector_destroy(GravityCssSelectorList* selector);
GravityCssSpecificity gravity_css_selector_specificity(const GravityCssSelectorList* selector);
bool gravity_css_selector_matches(const GravityCssSelectorList* selector,
                                  const GravityDocument* doc,
                                  GravityNodeId element);
bool gravity_css_selector_matches_scoped(const GravityCssSelectorList* selector,
                                         const GravityDocument* doc,
                                         GravityNodeId element,
                                         GravityNodeId scope_root);
bool gravity_css_selector_matches_with_states(const GravityCssSelectorList* selector,
                                              const GravityDocument* doc,
                                              GravityNodeId element,
                                              GravityNodeId scope_root,
                                              const GravityNodeInteractionState* states,
                                              size_t state_count);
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
const char* gravity_css_before_content_url_for_node(const GravityStyleTree* tree,
                                                    GravityNodeId node);
const char* gravity_css_after_content_url_for_node(const GravityStyleTree* tree,
                                                   GravityNodeId node);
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

const GravityComputedStyleExt* gravity_css_style_ext_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node);
bool gravity_css_line_break_strict_for_node(const GravityStyleTree* tree,
                                            GravityNodeId node);
/* Returns 0=auto/normal, 1=strict, 2=loose, 3=anywhere (CSS Text 3 §5.3). */
uint8_t gravity_css_line_break_mode_for_node(const GravityStyleTree* tree,
                                             GravityNodeId node);
const GravityComputedStyleExt* gravity_css_before_style_ext_for_node(const GravityStyleTree* tree,
                                                                       GravityNodeId node);
const GravityComputedStyleExt* gravity_css_after_style_ext_for_node(const GravityStyleTree* tree,
                                                                      GravityNodeId node);
const GravityCssGridTrack* gravity_css_grid_auto_cols_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                size_t* out_count);
const GravityCssGridTrack* gravity_css_grid_auto_rows_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                size_t* out_count);

typedef struct GravityCssGridNamedLine {
    const char* name;
    size_t name_len;
    int32_t line_index;
    bool is_in_repeat;
    bool is_after_repeat;
} GravityCssGridNamedLine;

typedef struct GravityCssGridPlacementToken {
    int32_t num;
    bool is_span;
    bool is_auto;
    bool has_explicit_num;
    const char* ident;
    size_t ident_len;
} GravityCssGridPlacementToken;

size_t gravity_css_grid_named_lines(const GravityStyleTree* tree,
                                    GravityNodeId node,
                                    bool is_col,
                                    const GravityCssGridNamedLine** out_lines,
                                    size_t* out_repeat_pattern_len,
                                    size_t* out_explicit_before_repeat);
bool gravity_css_grid_placement_spec(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     bool is_col,
                                     bool is_end,
                                     GravityCssGridPlacementToken* out_tok);
void gravity_css_grid_area_dimensions(const GravityStyleTree* tree,
                                    GravityNodeId node,
                                    size_t* out_cols,
                                    size_t* out_rows);
enum {
    GRAVITY_GRID_LANES_DIR_NORMAL = 0U,
    GRAVITY_GRID_LANES_DIR_ROW = 1U,
    GRAVITY_GRID_LANES_DIR_COLUMN = 2U,
    GRAVITY_GRID_LANES_DIR_AXIS_MASK = 3U,
    GRAVITY_GRID_LANES_DIR_FILL_REVERSE = 4U,
    GRAVITY_GRID_LANES_DIR_TRACK_REVERSE = 8U
};
uint8_t gravity_css_grid_lanes_direction(const GravityStyleTree* tree,
                                         GravityNodeId node);
void gravity_css_grid_subgrid_meta(const GravityStyleTree* tree,
                                   GravityNodeId node,
                                   bool is_col,
                                   size_t* out_after_repeat,
                                   size_t* out_area_lines_begin);
bool gravity_css_page_rule_info(const GravityStyleTree* tree,
                                GravityCssPageRuleInfo* out_info);
bool gravity_css_has_container_queries(const GravityStyleTree* tree);
GravityStatus gravity_css_resolve_styles_with_containers(
    const GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    size_t sheet_count,
    const GravityCssResolveOptions* options,
    const GravityCssContainerSizeEntry* container_sizes,
    size_t container_size_count,
    const GravityAllocator* allocator,
    GravityStyleTree** out_styles);
GravityStatus gravity_css_resolve_styles_scoped(
    const GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    const GravityNodeId* sheet_scopes,
    size_t sheet_count,
    const GravityCssResolveOptions* options,
    const GravityCssContainerSizeEntry* container_sizes,
    size_t container_size_count,
    const GravityAllocator* allocator,
    GravityStyleTree** out_styles);
GravityStatus gravity_css_resolve_styles_incremental(
    GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    const GravityNodeId* sheet_scopes,
    size_t sheet_count,
    uint64_t sheet_cache_epoch,
    const GravityCssResolveOptions* options,
    const GravityAllocator* allocator,
    GravityStyleTree** inout_styles);

size_t gravity_css_stylesheet_font_face_count(const GravityCssStylesheet* sheet);
bool gravity_css_stylesheet_font_face_at(const GravityCssStylesheet* sheet,
                                         size_t index,
                                         GravityCssFontFaceRule* out_rule);
size_t gravity_css_style_tree_font_face_count(const GravityStyleTree* tree);
bool gravity_css_style_tree_font_face_at(const GravityStyleTree* tree,
                                         size_t index,
                                         GravityCssFontFaceRule* out_rule);
/* Non-truncating @font-face resolved src URL (supports multi-KiB data: font URIs) and CSS Fonts 4 weight range. */
GravityStrSpan gravity_css_style_tree_font_face_src_url(const GravityStyleTree* tree,
                                                        size_t index);
bool gravity_css_style_tree_font_face_weight_range(const GravityStyleTree* tree,
                                                   size_t index,
                                                   uint16_t* out_min_weight,
                                                   uint16_t* out_max_weight);
bool gravity_css_style_tree_custom_scrollbar_size(const GravityStyleTree* tree,
                                                  float* out_width_px,
                                                  float* out_height_px);

const GravityComputedStyle* gravity_css_marker_style_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                GravityStrSpan* out_content);
const GravityComputedStyle* gravity_css_placeholder_style_for_node(const GravityStyleTree* tree,
                                                                     GravityNodeId node);
const GravityComputedStyle* gravity_css_first_line_style_for_node(const GravityStyleTree* tree,
                                                                    GravityNodeId node);
const GravityComputedStyle* gravity_css_first_letter_style_for_node(const GravityStyleTree* tree,
                                                                      GravityNodeId node);

bool gravity_css_eval_calc_for_property(const GravityStyleTree* tree,
                                        GravityNodeId node,
                                        const char* prop_name,
                                        size_t prop_len,
                                        const GravityCssCalcContext* ctx,
                                        GravityCssLength* out_result);
GravityStatus gravity_css_serialize_computed_style(const GravityComputedStyle* style,
                                                   const GravityComputedStyleExt* ext,
                                                   char* out_buf,
                                                   size_t out_cap,
                                                   size_t* out_len);
GravityStatus gravity_css_serialize_node_computed_style(const GravityStyleTree* tree,
                                                        GravityNodeId node,
                                                        char* out_buf,
                                                        size_t out_cap,
                                                        size_t* out_len);
GravityStatus gravity_css_serialize_node_computed_style_ex(const GravityStyleTree* tree,
                                                           GravityNodeId node,
                                                           const float* resolved_cols_px,
                                                           size_t resolved_col_count,
                                                           const float* resolved_rows_px,
                                                           size_t resolved_row_count,
                                                           char* out_buf,
                                                           size_t out_cap,
                                                           size_t* out_len);
GravityStatus gravity_css_serialize_node_computed_style_full(const GravityStyleTree* tree,
                                                             GravityNodeId node,
                                                             const float* resolved_cols_px,
                                                             size_t resolved_col_count,
                                                             const float* resolved_rows_px,
                                                             size_t resolved_row_count,
                                                             float used_width_px,
                                                             float used_height_px,
                                                             bool has_used_width,
                                                             bool has_used_height,
                                                             char* out_buf,
                                                             size_t out_cap,
                                                             size_t* out_len);
GravityStatus gravity_css_serialize_node_computed_style_with_insets(const GravityStyleTree* tree,
                                                                    GravityNodeId node,
                                                                    const float* resolved_cols_px,
                                                                    size_t resolved_col_count,
                                                                    const float* resolved_rows_px,
                                                                    size_t resolved_row_count,
                                                                    float used_width_px,
                                                                    float used_height_px,
                                                                    bool has_used_width,
                                                                    bool has_used_height,
                                                                    float inset_basis_w_px,
                                                                    float inset_basis_h_px,
                                                                    bool has_inset_basis,
                                                                    char* out_buf,
                                                                    size_t out_cap,
                                                                    size_t* out_len);
GravityStatus gravity_css_serialize_node_pre_anim_computed_style_with_insets(
    const GravityStyleTree* tree,
    GravityNodeId node,
    const float* resolved_cols_px,
    size_t resolved_col_count,
    const float* resolved_rows_px,
    size_t resolved_row_count,
    float used_width_px,
    float used_height_px,
    bool has_used_width,
    bool has_used_height,
    float inset_basis_w_px,
    float inset_basis_h_px,
    bool has_inset_basis,
    char* out_buf,
    size_t out_cap,
    size_t* out_len);
GravityStatus gravity_css_serialize_node_pre_anim_computed_style_with_box_metrics(
    const GravityStyleTree* tree,
    GravityNodeId node,
    const float* resolved_cols_px,
    size_t resolved_col_count,
    const float* resolved_rows_px,
    size_t resolved_row_count,
    float used_width_px,
    float used_height_px,
    bool has_used_width,
    bool has_used_height,
    float inset_basis_w_px,
    float inset_basis_h_px,
    bool has_inset_basis,
    const float* used_margin_trbl_px,
    const float* used_padding_trbl_px,
    char* out_buf,
    size_t out_cap,
    size_t* out_len);
GravityStatus gravity_css_serialize_node_pre_anim_computed_style_with_grid_bounds(
    const GravityStyleTree* tree,
    GravityNodeId node,
    const float* resolved_cols_px,
    size_t resolved_col_count,
    const float* resolved_rows_px,
    size_t resolved_row_count,
    size_t col_explicit_offset,
    size_t col_explicit_count,
    size_t row_explicit_offset,
    size_t row_explicit_count,
    float used_width_px,
    float used_height_px,
    bool has_used_width,
    bool has_used_height,
    float inset_basis_w_px,
    float inset_basis_h_px,
    bool has_inset_basis,
    const float* used_margin_trbl_px,
    const float* used_padding_trbl_px,
    char* out_buf,
    size_t out_cap,
    size_t* out_len);
GravityStatus gravity_css_serialize_pseudo_computed_style(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          const char* pseudo_utf8,
                                                          size_t pseudo_len,
                                                          char* out_buf,
                                                          size_t out_cap,
                                                          size_t* out_len);
bool gravity_css_supports_property_value(const char* prop_utf8,
                                         size_t prop_len,
                                         const char* val_utf8,
                                         size_t val_len);
bool gravity_css_supports_condition(const char* cond_utf8, size_t cond_len);
bool gravity_css_validate_inline_property(const char* prop_utf8,
                                          size_t prop_len,
                                          const char* val_utf8,
                                          size_t val_len,
                                          char* out_buf,
                                          size_t out_cap,
                                          size_t* out_len);
bool gravity_css_is_supported_property(const char* prop_utf8, size_t prop_len);
bool gravity_css_canonical_property_name(const char* prop_utf8,
                                         size_t prop_len,
                                         char* out_buf,
                                         size_t out_cap,
                                         size_t* out_len);
bool gravity_css_calc_size_basis(const GravityStyleTree* tree,
                                 GravityNodeId node,
                                 uint8_t slot,
                                 GravityCssLength* out_basis,
                                 bool* out_is_any);
bool gravity_css_eval_calc_size_slot(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     uint8_t slot,
                                     float basis_resolved_px,
                                     float percentage_basis_px,
                                     float* out_px);
bool gravity_css_fit_content_limit(const GravityStyleTree* tree,
                                   GravityNodeId node,
                                   uint8_t slot,
                                   GravityCssLength* out_limit);
bool gravity_css_resolve_border_radius_px(const GravityStyleTree* tree,
                                          GravityNodeId node,
                                          float border_box_width_px,
                                          GravityCssCornerRadii* out_radii);
bool gravity_css_resolve_position_area(const GravityStyleTree* tree,
                                       GravityNodeId node,
                                       GravityCssWritingMode cb_wm,
                                       GravityCssDirection cb_dir,
                                       GravityCssPositionAreaTracks* out_tracks);
size_t gravity_css_build_position_try_candidates(const GravityStyleTree* tree,
                                                 GravityNodeId node,
                                                 GravityCssWritingMode cb_wm,
                                                 GravityCssDirection cb_dir,
                                                 GravityCssPositionTryCandidate* out_candidates,
                                                 size_t max_candidates,
                                                 GravityCssPositionTryOrder* out_order);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CSS_CSS_H */
