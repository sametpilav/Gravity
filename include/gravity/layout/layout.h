#ifndef GRAVITY_LAYOUT_LAYOUT_H
#define GRAVITY_LAYOUT_LAYOUT_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t GravityBoxId;

enum {
    GRAVITY_BOX_INVALID = 0
};

typedef enum GravityBoxKind {
    GRAVITY_BOX_NONE = 0,
    GRAVITY_BOX_BLOCK,
    GRAVITY_BOX_INLINE,
    GRAVITY_BOX_INLINE_BLOCK,
    GRAVITY_BOX_FLEX,
    GRAVITY_BOX_GRID,
    GRAVITY_BOX_TEXT,
    GRAVITY_BOX_ANONYMOUS_BLOCK,
    GRAVITY_BOX_TABLE,
    GRAVITY_BOX_TABLE_ROW,
    GRAVITY_BOX_TABLE_CELL
} GravityBoxKind;

typedef struct GravityRect {
    float x;
    float y;
    float width;
    float height;
} GravityRect;

typedef struct GravityEdgeSizes {
    float top;
    float right;
    float bottom;
    float left;
} GravityEdgeSizes;

typedef struct GravityTextMetrics {
    float width_px;
    float ascent_px;
    float descent_px;
} GravityTextMetrics;

typedef GravityTextMetrics (*GravityMeasureTextFn)(const char* utf8,
                                                   size_t len,
                                                   float font_size_px,
                                                   uint16_t font_weight,
                                                   void* user_ctx);

typedef GravityTextMetrics (*GravityMeasureTextFamilyFn)(const char* utf8,
                                                         size_t len,
                                                         float font_size_px,
                                                         uint16_t font_weight,
                                                         const char* font_family_utf8,
                                                         size_t font_family_len,
                                                         bool italic,
                                                         void* user_ctx);

typedef float (*GravityNormalLineHeightFamilyFn)(float font_size_px,
                                                 uint16_t font_weight,
                                                 const char* font_family_utf8,
                                                 size_t font_family_len,
                                                 bool italic,
                                                 void* user_ctx);

typedef struct GravityTextPort {
    GravityMeasureTextFn measure_text;
    void* user_ctx;
    /* Optional CSS Fonts 4 §5.2 family/style-aware callback; NULL falls back to measure_text. */
    GravityMeasureTextFamilyFn measure_text_family;
    /* Optional CSS Inline 3 §2.2 / OpenType 1.9 normal line-height (ascent + descent + lineGap). */
    GravityNormalLineHeightFamilyFn normal_line_height_family;
    /* Optional OpenType OS/2 sxHeight (ex) & sCapHeight (cap) metric callbacks. */
    GravityNormalLineHeightFamilyFn ex_height_family;
    GravityNormalLineHeightFamilyFn cap_height_family;
} GravityTextPort;

typedef void (*GravityShapeTextFn)(const char* utf8,
                                   size_t len,
                                   float font_size_px,
                                   uint16_t font_weight,
                                   GravityCssDirection direction,
                                   float* out_advance_px,
                                   void* user_ctx);

typedef void (*GravityShapeTextFamilyFn)(const char* utf8,
                                         size_t len,
                                         float font_size_px,
                                         uint16_t font_weight,
                                         GravityCssDirection direction,
                                         const char* font_family_utf8,
                                         size_t font_family_len,
                                         bool italic,
                                         float* out_advance_px,
                                         void* user_ctx);

typedef struct GravityTextShapingPort {
    GravityShapeTextFn shape_run;
    void* user_ctx;
    /* Optional CSS Fonts 4 §5.2 family/style-aware callback; NULL falls back to shape_run. */
    GravityShapeTextFamilyFn shape_run_family;
} GravityTextShapingPort;

typedef struct GravityScrollOffsetEntry {
    GravityNodeId scroll_container;
    float scroll_x_px;
    float scroll_y_px;
} GravityScrollOffsetEntry;

typedef enum GravityNodeImageRole {
    GRAVITY_NODE_IMAGE_CONTENT = 0,
    GRAVITY_NODE_IMAGE_BEFORE = 1,
    GRAVITY_NODE_IMAGE_AFTER = 2,
    GRAVITY_NODE_IMAGE_BACKGROUND = 3,
    GRAVITY_NODE_IMAGE_MASK = 4,
    GRAVITY_NODE_IMAGE_OVERFLOW_CONTENT = 5,
    GRAVITY_NODE_IMAGE_CONTENT_BAKED_TRANSFORM = 6,
    GRAVITY_NODE_IMAGE_BEFORE_BACKGROUND = 7,
    GRAVITY_NODE_IMAGE_AFTER_BACKGROUND = 8,
    GRAVITY_NODE_IMAGE_BEFORE_MASK = 9,
    GRAVITY_NODE_IMAGE_AFTER_MASK = 10
} GravityNodeImageRole;

typedef struct GravityNodeIntrinsicSize {
    GravityNodeId dom_node;
    float width_px;
    float height_px;
    uint8_t pseudo_kind;
} GravityNodeIntrinsicSize;

typedef struct GravityLayoutOptions {
    float viewport_width_px;
    float viewport_height_px;
    size_t max_layout_depth;
    GravityTextPort text_port;
    GravityTextShapingPort shaping_port;
    float scroll_x_px;
    float scroll_y_px;
    const GravityScrollOffsetEntry* scroll_offsets;
    size_t scroll_offset_count;
    const GravityNodeIntrinsicSize* intrinsic_sizes;
    size_t intrinsic_size_count;
    float scrollbar_width_px;
    float scrollbar_height_px;
    bool pixel_snap;
} GravityLayoutOptions;

typedef struct GravityLayoutBoxView {
    GravityBoxId id;
    GravityBoxKind kind;
    GravityNodeId dom_node;
    GravityBoxId parent;
    GravityBoxId first_child;
    GravityBoxId next_sibling;
    GravityRect border_box;
    GravityRect content_box;
    GravityEdgeSizes margin;
    GravityEdgeSizes padding;
    GravityEdgeSizes border;
    GravityComputedStyle style;
    GravityStrSpan text;
    uint8_t pseudo_kind;
    GravityNodeId pseudo_host_node;
} GravityLayoutBoxView;

typedef struct GravityLayoutTree GravityLayoutTree;

GravityLayoutOptions gravity_layout_default_options(void);
GravityTextMetrics gravity_layout_default_measure_text(const char* utf8,
                                                       size_t len,
                                                       float font_size_px,
                                                       uint16_t font_weight);

GravityStatus gravity_layout_compute(const GravityDocument* doc,
                                     const GravityStyleTree* styles,
                                     const GravityLayoutOptions* options,
                                     const GravityAllocator* allocator,
                                     GravityLayoutTree** out_layout);
void gravity_layout_destroy(GravityLayoutTree* tree);

size_t gravity_layout_box_count(const GravityLayoutTree* tree);
GravityBoxId gravity_layout_root_box(const GravityLayoutTree* tree);
bool gravity_layout_get_box(const GravityLayoutTree* tree,
                            GravityBoxId box,
                            GravityLayoutBoxView* out_view);
GravityBoxId gravity_layout_box_for_node(const GravityLayoutTree* tree, GravityNodeId node);
GravityNodeId gravity_layout_hit_test(const GravityLayoutTree* tree, float x_px, float y_px);
bool gravity_layout_box_scroll_size(const GravityLayoutTree* tree,
                                    GravityBoxId box,
                                    float* out_scroll_w,
                                    float* out_scroll_h);
bool gravity_layout_box_sticky_metrics(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       float* out_cum_shift_x,
                                       float* out_cum_shift_y,
                                       float* out_sp_w,
                                       float* out_sp_h);
bool gravity_layout_grid_resolved_tracks(const GravityLayoutTree* tree,
                                         GravityBoxId box,
                                         const float** out_cols,
                                         size_t* out_col_count,
                                         const float** out_rows,
                                         size_t* out_row_count);
bool gravity_layout_grid_resolved_track_bounds(const GravityLayoutTree* tree,
                                               GravityBoxId box,
                                               size_t* out_col_explicit_offset,
                                               size_t* out_col_explicit_count,
                                               size_t* out_row_explicit_offset,
                                               size_t* out_row_explicit_count);
bool gravity_layout_viewport_size(const GravityLayoutTree* tree,
                                  float* out_width_px,
                                  float* out_height_px);
bool gravity_layout_pixel_snap(const GravityLayoutTree* tree);
typedef struct GravityCollapsedBorderSeg {
    GravityBoxId table_box;
    GravityRect rect;
    GravityCssBorderStyle style;
    GravityCssColor color;
    bool is_vertical;
} GravityCollapsedBorderSeg;

bool gravity_layout_box_has_synthetic_clip(const GravityLayoutTree* tree, GravityBoxId box);
size_t gravity_layout_collapsed_border_count(const GravityLayoutTree* tree);
bool gravity_layout_collapsed_border_at(const GravityLayoutTree* tree,
                                        size_t index,
                                        GravityCollapsedBorderSeg* out_seg);

const GravityComputedStyleExt* gravity_layout_box_style_ext(const GravityLayoutTree* tree,
                                                            GravityBoxId box);
bool gravity_layout_box_multicol_geometry(const GravityLayoutTree* tree,
                                          GravityBoxId box,
                                          uint32_t* out_column_count,
                                          float* out_column_width_px,
                                          float* out_column_gap_px);

typedef struct GravityMulticolProjectionView {
    bool active;
    bool is_vert;
    bool vert_rl;
    bool rtl;
    uint32_t col_count;
    uint32_t page_count;
    float col_inline_size;
    float col_gap;
    float page_block_size;
    float strip_origin_b;
    GravityRect content_rect;
} GravityMulticolProjectionView;

typedef struct GravityTextLineFragmentView {
    GravityRect content_box;
    GravityStrSpan text;
} GravityTextLineFragmentView;

size_t gravity_layout_box_text_fragment_count(const GravityLayoutTree* tree,
                                              GravityBoxId box);

bool gravity_layout_box_text_fragment_at(const GravityLayoutTree* tree,
                                         GravityBoxId box,
                                         size_t index,
                                         GravityTextLineFragmentView* out_frag);

bool gravity_layout_box_multicol_projection(const GravityLayoutTree* tree,
                                            GravityBoxId box,
                                            GravityMulticolProjectionView* out_proj);

bool gravity_layout_box_multicol_page_range(const GravityLayoutTree* tree,
                                            GravityBoxId box,
                                            uint32_t page_index,
                                            float* out_start_b,
                                            float* out_end_b);

size_t gravity_layout_node_client_rects(const GravityLayoutTree* tree,
                                        GravityNodeId node,
                                        GravityRect* out_rects,
                                        size_t cap);

bool gravity_layout_get_precise_height(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       double* out_height);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_LAYOUT_LAYOUT_H */
