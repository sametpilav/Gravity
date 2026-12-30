#ifndef GRAVITY_LAYOUT_INTERNAL_HPP
#define GRAVITY_LAYOUT_INTERNAL_HPP

#include "gravity/layout/layout.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gravity::layout_internal {

struct BoxRecord {
    GravityBoxKind kind = GRAVITY_BOX_NONE;
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    GravityBoxId parent = GRAVITY_BOX_INVALID;
    GravityBoxId first_child = GRAVITY_BOX_INVALID;
    GravityBoxId last_child = GRAVITY_BOX_INVALID;
    GravityBoxId next_sibling = GRAVITY_BOX_INVALID;
    GravityRect border_box{};
    GravityRect content_box{};
    GravityEdgeSizes margin{};
    GravityEdgeSizes padding{};
    GravityEdgeSizes border{};
    GravityComputedStyle style{};
    std::string text;
    struct TextLineFragment {
        GravityRect content_box{};
        std::string text;
    };
    std::vector<TextLineFragment> text_line_frags;
    float scroll_width = 0.0F;
    float scroll_height = 0.0F;
    float static_pos_x = 0.0F;
    float static_pos_y = 0.0F;
    GravityRect inline_first_frag{};
    GravityRect inline_last_frag{};
    std::vector<GravityRect> inline_line_frags;
    GravityRect oof_cb_rect{};
    GravityRect oof_align_rect{};
    bool has_inline_frags = false;
    bool has_oof_cb_override = false;
    bool has_oof_align_rect = false;
    bool oof_queued = false;
    bool has_static_pos = false;
    bool static_pos_from_right = false;
    bool static_pos_from_bottom = false;
    bool has_intrinsic_hint = false;
    bool has_intrinsic_ratio = false;
    bool is_stretched_grid_item = false;
    bool oof_width_pre_resolved = false;
    bool oof_height_pre_resolved = false;
    bool synthetic_clip = false;
    bool is_visual_first_flex_line = false;
    bool is_visual_last_flex_line = false;
    bool line_clamp_has_baseline = false;
    float line_clamp_first_bl_offset = 0.0F;
    float line_clamp_last_bl_offset = 0.0F;
    bool has_intrinsic_ratio_only = false;
    float intrinsic_hint_w = 0.0F;
    float intrinsic_hint_h = 0.0F;
    uint32_t multicol_count = 0U;
    float multicol_col_w = 0.0F;
    double precise_border_h = -1.0;
    float multicol_gap = 0.0F;
    float sticky_shift_x = 0.0F;
    float sticky_shift_y = 0.0F;
    float sticky_sp_w = 0.0F;
    float sticky_sp_h = 0.0F;
    bool has_sticky_sp = false;
    uint8_t pseudo_kind = 0U;
    GravityNodeId pseudo_host_node = GRAVITY_NODE_INVALID;
    std::vector<float> resolved_grid_cols;
    std::vector<float> resolved_grid_rows;
    size_t resolved_grid_col_explicit_offset = 0U;
    size_t resolved_grid_row_explicit_offset = 0U;
    size_t resolved_grid_col_explicit_count = 0U;
    size_t resolved_grid_row_explicit_count = 0U;
};

inline bool is_vertical_writing_mode(GravityCssWritingMode wm) noexcept {
    return wm != GRAVITY_WM_HORIZONTAL_TB;
}

inline bool is_vertical_rl_order(GravityCssWritingMode wm) noexcept {
    return wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_SIDEWAYS_RL;
}

inline bool is_flex_wrap_reverse(GravityCssFlexWrap fw) noexcept {
    return fw == GRAVITY_FLEX_WRAP_REVERSE || fw == GRAVITY_FLEX_WRAP_REVERSE_BALANCE;
}

inline bool is_flex_wrap_balance(GravityCssFlexWrap fw) noexcept {
    return fw == GRAVITY_FLEX_WRAP_BALANCE || fw == GRAVITY_FLEX_WRAP_REVERSE_BALANCE;
}

struct FloatRect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    GravityCssFloat side = GRAVITY_FLOAT_NONE;
    GravityBoxId box_id = GRAVITY_BOX_INVALID;
    float pre_clear_y = 0.0F;
};

struct FloatTracker {
    std::vector<FloatRect> floats;

    float lowest_y_for_clear_range(size_t begin_idx,
                                   size_t end_idx,
                                   GravityCssClear clr,
                                   float fallback_y) const noexcept {
        float y = fallback_y;
        const size_t lim = std::min(end_idx, floats.size());
        for (size_t i = begin_idx; i < lim; ++i) {
            const FloatRect& f = floats[i];
            if (clr == GRAVITY_CLEAR_BOTH ||
                (clr == GRAVITY_CLEAR_LEFT && f.side == GRAVITY_FLOAT_LEFT) ||
                (clr == GRAVITY_CLEAR_RIGHT && f.side == GRAVITY_FLOAT_RIGHT)) {
                y = std::max(y, f.y + f.height);
            }
        }
        return y;
    }

    float lowest_y_for_clear(GravityCssClear clr, float fallback_y) const noexcept {
        return lowest_y_for_clear_range(0U, floats.size(), clr, fallback_y);
    }

    void available_band(float y, float band_h, float container_x, float container_w,
                        float& out_left_x, float& out_avail_w) const noexcept {
        float left = container_x;
        float right = container_x + container_w;
        for (const FloatRect& f : floats) {
            if (f.y < y + band_h && (f.y + f.height) > y) {
                if (f.side == GRAVITY_FLOAT_LEFT) {
                    left = std::max(left, f.x + f.width);
                } else if (f.side == GRAVITY_FLOAT_RIGHT) {
                    right = std::min(right, f.x);
                }
            }
        }
        out_left_x = left;
        out_avail_w = std::max(0.0F, right - left);
    }

    float max_bottom() const noexcept {
        float y = 0.0F;
        for (const FloatRect& f : floats) y = std::max(y, f.y + f.height);
        return y;
    }
};

struct CollapsedBlockOutcome {
    float used_height = 0.0F;
    float top_collapsed_margin = 0.0F;
    float bottom_collapsed_margin = 0.0F;
    bool collapsed_top_with_first_child = false;
    bool collapsed_bottom_with_last_child = false;
    bool is_self_collapsing = false;
};

struct IntrinsicSizes {
    float min_content_width = 0.0F;
    float max_content_width = 0.0F;
};

float resolve_length_px(GravityCssLength len, float basis_px, float fallback_px) noexcept;
float resolve_box_prop_px(const GravityLayoutTree* tree,
                          GravityBoxId box,
                          std::string_view prop_name,
                          GravityCssLength len,
                          float basis_px,
                          float fallback_px) noexcept;
const GravityComputedStyleExt* box_ext(const GravityLayoutTree* tree, GravityBoxId box) noexcept;
bool is_inline_display(GravityCssDisplay d) noexcept;
bool is_out_of_flow(const BoxRecord& b) noexcept;
bool establishes_bfc(const GravityLayoutTree* tree, const BoxRecord& b) noexcept;
float clamp_dimension(float val, GravityCssLength min_l, GravityCssLength max_l, float basis_px) noexcept;
float clamp_dimension_box(const GravityLayoutTree* tree,
                          GravityBoxId box,
                          bool is_width,
                          float val,
                          GravityCssLength min_l,
                          GravityCssLength max_l,
                          float basis_px,
                          const IntrinsicSizes* intr_opt = nullptr) noexcept;
GravityEdgeSizes resolve_edges_px(const GravityCssEdges& edges, float basis_px) noexcept;
GravityEdgeSizes resolve_box_edges_px(const GravityLayoutTree* tree,
                                      GravityBoxId box,
                                      bool is_margin,
                                      float basis_px) noexcept;
void update_border_box_from_content(BoxRecord& b) noexcept;
void shift_box_subtree(GravityLayoutTree* tree, GravityBoxId box, float dx, float dy) noexcept;
GravityBoxId create_synthetic_box(GravityLayoutTree* tree,
                                  GravityBoxKind kind,
                                  const GravityComputedStyle& style);
void insert_box_before(GravityLayoutTree* tree,
                       GravityBoxId parent,
                       GravityBoxId sibling_after,
                       GravityBoxId new_box) noexcept;
void remove_box_from_parent(GravityLayoutTree* tree,
                            GravityBoxId parent,
                            GravityBoxId target) noexcept;

bool font_is_explicit_non_ahem(const GravityComputedStyleExt* ex) noexcept;

GravityTextMetrics measure_text(const GravityLayoutOptions& opts,
                                std::string_view text,
                                float font_size_px,
                                uint16_t font_weight,
                                float letter_spacing_px = 0.0F,
                                float word_spacing_px = 0.0F,
                                bool force_default_metrics = false,
                                float override_advance_em = 0.0F,
                                const GravityComputedStyleExt* style_ext = nullptr) noexcept;

IntrinsicSizes compute_intrinsic_sizes(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       const GravityLayoutOptions& opts,
                                       bool ignore_specified_width = false,
                                       bool clamp_root_min_max = true);
IntrinsicSizes compute_grid_intrinsic_sizes(const GravityLayoutTree* tree,
                                            GravityBoxId grid_box,
                                            const GravityLayoutOptions& opts);

void compute_relative_inset_offset(const GravityLayoutTree* tree,
                                   GravityBoxId box,
                                   float container_content_width,
                                   float container_content_height,
                                   bool container_is_rtl,
                                   float& out_dx,
                                   float& out_dy) noexcept;

void select_container_baseline_children(const GravityLayoutTree* tree,
                                        const BoxRecord& b,
                                        bool vertical_cross_axis,
                                        bool want_last,
                                        std::vector<GravityBoxId>& out_children,
                                        bool& out_child_last) noexcept;

float compute_box_baseline_offset(const GravityLayoutTree* tree,
                                  GravityBoxId box,
                                  bool use_last_line,
                                  bool* out_has_baseline = nullptr,
                                  bool use_central_baseline = false,
                                  bool margin_bottom_fallback = true) noexcept;
bool is_fieldset_element(const GravityLayoutTree* tree, GravityBoxId box) noexcept;
GravityBoxId find_fieldset_rendered_legend(const GravityLayoutTree* tree,
                                           GravityBoxId fieldset_box) noexcept;
bool resolve_multicol_baseline_offset(const GravityLayoutTree* tree,
                                      GravityBoxId mc_box,
                                      bool use_last,
                                      bool is_vert,
                                      bool from_right,
                                      bool mixed_uses_central,
                                      float& out_abs_pos) noexcept;

void layout_box_node(GravityLayoutTree* tree,
                     const GravityStyleTree* styles,
                     GravityBoxId box,
                     float container_content_width,
                     float container_content_height,
                     bool has_definite_width,
                     const GravityLayoutOptions& opts,
                     size_t depth,
                     FloatTracker* inherited_bfc_floats = nullptr,
                     float parent_collapsed_top_margin = 0.0F,
                     CollapsedBlockOutcome* out_outcome = nullptr);

void layout_block_children(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_x,
                           float content_y,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           FloatTracker* bfc_floats,
                           float& out_used_height,
                           CollapsedBlockOutcome* out_outcome = nullptr,
                           float* out_used_width = nullptr);

void layout_inline_run_boxes(GravityLayoutTree* tree,
                             const GravityStyleTree* styles,
                             const std::vector<GravityBoxId>& inline_boxes,
                             FloatTracker& floats,
                             float content_x,
                             float& cur_y,
                             float content_width,
                             GravityCssTextAlign text_align,
                             GravityCssDirection base_dir,
                             const GravityLayoutOptions& opts,
                             size_t depth,
                             GravityBoxId container_box = GRAVITY_BOX_INVALID,
                             float content_height = 0.0F,
                             bool has_definite_height = false,
                             float* out_block_used_w = nullptr);

void position_all_out_of_flow(GravityLayoutTree* tree,
                              const GravityStyleTree* styles,
                              const GravityLayoutOptions& opts,
                              size_t depth);

void apply_sticky_offsets_pass(GravityLayoutTree* tree,
                               const GravityLayoutOptions& opts) noexcept;

void compute_stretch_effective_margins(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       bool is_width,
                                       float raw_m_start,
                                       float raw_m_end,
                                       float& out_m_start,
                                       float& out_m_end) noexcept;

void apply_transformed_scrollable_overflow(GravityLayoutTree* tree,
                                           GravityBoxId container,
                                           float content_width,
                                           float content_height,
                                           bool is_flex_container) noexcept;

void layout_flex_container(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height,
                           float cb_content_height = -1.0F);

void layout_grid_container(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height,
                           float indef_min_height = 0.0F);

void layout_table_container(GravityLayoutTree* tree,
                            const GravityStyleTree* styles,
                            GravityBoxId container,
                            float content_width,
                            float content_height,
                            float container_content_height,
                            bool has_definite_width,
                            bool has_definite_height,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            float& out_used_height,
                            float avail_border_box_w = -1.0F);

IntrinsicSizes compute_table_intrinsic_sizes(const GravityLayoutTree* tree,
                                             GravityBoxId table_box,
                                             const GravityLayoutOptions& opts);

struct SubgridAxisOverride {
    bool has_cols = false;
    bool has_rows = false;
    bool auto_cols_from_span = false;
    bool auto_rows_from_span = false;
    size_t span_col_count = 0U;
    size_t span_row_count = 0U;
    std::vector<float> col_widths;
    std::vector<float> row_heights;
    bool has_col_offsets = false;
    bool has_row_offsets = false;
    std::vector<float> col_offsets;
    std::vector<float> row_offsets;
    float col_gap = 0.0F;
    float row_gap = 0.0F;
    bool has_col_gap = false;
    bool has_row_gap = false;
    std::vector<std::vector<std::string>> col_line_names;
    std::vector<std::vector<std::string>> row_line_names;
    bool has_resolved = false;
    std::vector<float> resolved_col_widths;
    std::vector<float> resolved_row_heights;
};

struct MulticolProjection {
    bool active = false;
    bool is_vert = false;
    bool vert_rl = false;
    bool rtl = false;
    uint32_t col_count = 1U;
    uint32_t page_count = 1U;
    float col_inline_size = 0.0F;
    float col_gap = 0.0F;
    float page_block_size = 0.0F;
    float strip_origin_b = 0.0F;
    float col_start_b = 0.0F;
    GravityRect content_rect{};
    std::vector<float> page_starts;
    std::vector<float> page_ends;
    std::vector<GravityBoxId> leading_spanners;
    std::vector<GravityBoxId> trailing_spanners;
};

} /* namespace gravity::layout_internal */

struct GravityLayoutTree {
    const GravityAllocator* allocator = nullptr;
    GravityLayoutOptions options{};
    std::vector<gravity::layout_internal::BoxRecord> boxes;
    std::vector<GravityBoxId> node_to_box;
    std::vector<GravityBoxId> deferred_oof_boxes;
    std::vector<GravityCollapsedBorderSeg> collapsed_border_segs;
    std::unordered_map<GravityBoxId, gravity::layout_internal::SubgridAxisOverride> subgrid_overrides;
    std::unordered_map<GravityBoxId, gravity::layout_internal::MulticolProjection> multicol_projections;
    std::unordered_map<GravityBoxId, GravityComputedStyleExt> synthetic_exts;
    GravityBoxId root_box = GRAVITY_BOX_INVALID;
    const GravityDocument* document = nullptr;
    const GravityStyleTree* styles = nullptr;
};

#endif /* GRAVITY_LAYOUT_INTERNAL_HPP */
