#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kEps = 1e-4F;
constexpr float kInfinitySize = 1e9F;

struct FlexItem {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    float base_main = 0.0F;
    float target_main = 0.0F;
    float min_main = 0.0F;
    float max_main = kInfinitySize;
    float cross_size = 0.0F;
    float content_main_chrome = 0.0F;
    float outer_main_chrome = 0.0F;
    float outer_cross_chrome = 0.0F;
    float grow = 0.0F;
    float shrink = 1.0F;
    float strut_cross = 0.0F;
    bool margin_main_start_auto = false;
    bool margin_main_end_auto = false;
    bool margin_cross_start_auto = false;
    bool margin_cross_end_auto = false;
    bool is_collapsed = false;
    bool frozen = false;
};

struct FlexLine {
    size_t start_idx = 0U;
    size_t count = 0U;
    float cross_size = 0.0F;
};

GravityCssAlign mirror_align_for_reverse(GravityCssAlign a, bool rev) noexcept {
    if (!rev) return a;
    if (a == GRAVITY_ALIGN_FLEX_START) return GRAVITY_ALIGN_FLEX_END;
    if (a == GRAVITY_ALIGN_FLEX_END) return GRAVITY_ALIGN_FLEX_START;
    return a;
}

void compute_just_offsets(GravityCssAlign align,
                          float free_space,
                          size_t count,
                          float gap,
                          float& out_initial_offset,
                          float& out_step_gap) noexcept {
    out_initial_offset = 0.0F;
    out_step_gap = gap;
    if (count == 0U || free_space <= 0.0F) return;
    switch (align) {
        case GRAVITY_ALIGN_FLEX_END:
            out_initial_offset = free_space;
            break;
        case GRAVITY_ALIGN_CENTER:
            out_initial_offset = free_space * kHalf;
            break;
        case GRAVITY_ALIGN_SPACE_BETWEEN:
            if (count > 1U) {
                out_step_gap = gap + free_space / static_cast<float>(count - 1U);
            }
            break;
        case GRAVITY_ALIGN_SPACE_AROUND: {
            const float unit = free_space / static_cast<float>(count);
            out_initial_offset = unit * kHalf;
            out_step_gap = gap + unit;
            break;
        }
        case GRAVITY_ALIGN_SPACE_EVENLY: {
            const float unit = free_space / static_cast<float>(count + 1U);
            out_initial_offset = unit;
            out_step_gap = gap + unit;
            break;
        }
        default:
            break;
    }
}

void resolve_flex_line_lengths(std::vector<FlexItem>& items,
                               size_t start,
                               size_t count,
                               float avail_main,
                               bool has_definite_main) noexcept {
    float initial_used = 0.0F;
    for (size_t i = 0U; i < count; ++i) {
        FlexItem& it = items[start + i];
        it.target_main = std::clamp(it.base_main, it.min_main, it.max_main);
        it.frozen = false;
        initial_used += it.base_main + it.outer_main_chrome;
    }
    if (!has_definite_main) {
        /* Indefinite main container (e.g. column flex height: auto): freeze at clamped base_main */
        return;
    }

    const bool growing = (avail_main >= initial_used);
    for (size_t iter = 0U; iter <= count; ++iter) {
        float free_space = avail_main;
        float weight_sum = 0.0F;
        size_t unfrozen_count = 0U;
        for (size_t i = 0U; i < count; ++i) {
            FlexItem& it = items[start + i];
            free_space -= it.outer_main_chrome;
            if (it.frozen) {
                free_space -= it.target_main;
            } else {
                free_space -= it.base_main;
                weight_sum += growing ? it.grow : (it.shrink * std::max(1.0F, it.base_main));
                ++unfrozen_count;
            }
        }
        if (unfrozen_count == 0U) break;

        if ((growing && free_space > kEps && weight_sum > kEps) ||
            (!growing && free_space < -kEps && weight_sum > kEps)) {
            for (size_t i = 0U; i < count; ++i) {
                FlexItem& it = items[start + i];
                if (it.frozen) continue;
                const float ratio = growing ? (it.grow / weight_sum)
                                            : ((it.shrink * std::max(1.0F, it.base_main)) / weight_sum);
                it.target_main = it.base_main + free_space * ratio;
            }
        }

        bool clamped_any = false;
        for (size_t i = 0U; i < count; ++i) {
            FlexItem& it = items[start + i];
            if (it.frozen) continue;
            const float clamped = std::clamp(it.target_main, it.min_main, it.max_main);
            if (std::fabs(clamped - it.target_main) > kEps) {
                it.target_main = clamped;
                it.frozen = true;
                clamped_any = true;
            }
        }
        if (!clamped_any) break;
    }
}

struct GridPlacedItem {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    size_t col = 0U;
    size_t col_span = 1U;
    size_t row = 0U;
    size_t row_span = 1U;
    IntrinsicSizes intr{};
};

struct GridTrackSpec {
    GravityCssLength min_len{};
    GravityCssLength max_len{};
    bool is_minmax = false;
};

struct GridModel {
    std::vector<GridTrackSpec> cols;
    std::vector<GridTrackSpec> rows;
    std::vector<GridPlacedItem> placed;
    std::vector<GravityBoxId> oof_children;
    bool col_auto_fill = false;
    bool col_auto_fit = false;
    float col_gap = 0.0F;
    float row_gap = 0.0F;
};

float eval_track_min_px(const GridTrackSpec& tr, float avail_px, float intr_min, float intr_max) noexcept {
    const GravityCssLength& l = tr.min_len;
    if (l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC) {
        return resolve_length_px(l, avail_px, 0.0F);
    }
    if (l.unit == GRAVITY_LEN_MIN_CONTENT) return intr_min;
    if (l.unit == GRAVITY_LEN_MAX_CONTENT) return intr_max;
    if (l.unit == GRAVITY_LEN_AUTO) return intr_min;
    return 0.0F;
}

float eval_track_max_px(const GridTrackSpec& tr, float avail_px, float intr_min, float intr_max) noexcept {
    const GravityCssLength& l = tr.is_minmax ? tr.max_len : tr.min_len;
    if (l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC) {
        return resolve_length_px(l, avail_px, 0.0F);
    }
    if (l.unit == GRAVITY_LEN_MIN_CONTENT) return intr_min;
    if (l.unit == GRAVITY_LEN_MAX_CONTENT || l.unit == GRAVITY_LEN_AUTO) return intr_max;
    if (l.unit == GRAVITY_LEN_FR) return kInfinitySize;
    return intr_max;
}

float track_fr(const GridTrackSpec& tr) noexcept {
    const GravityCssLength& l = tr.is_minmax ? tr.max_len : tr.min_len;
    return l.unit == GRAVITY_LEN_FR ? std::max(0.0F, l.value) : 0.0F;
}

void build_grid_model(GravityLayoutTree* tree,
                      const GravityStyleTree* styles,
                      GravityBoxId container,
                      float avail_width,
                      float avail_height,
                      const GravityLayoutOptions& opts,
                      bool collect_oof,
                      GridModel& out_model) {
    const BoxRecord& cbox = tree->boxes[container];
    const GravityComputedStyleExt* cex = box_ext(tree, container);
    out_model.col_gap = resolve_box_prop_px(tree, container, "column-gap", cbox.style.column_gap, avail_width, 0.0F);
    out_model.row_gap = resolve_box_prop_px(tree, container, "row-gap", cbox.style.row_gap, avail_height, 0.0F);

    size_t tmpl_col_count = 0U;
    const GravityCssGridTrack* tmpl_cols =
        gravity_css_grid_cols_for_node(styles, cbox.dom_node, &tmpl_col_count);
    size_t tmpl_row_count = 0U;
    const GravityCssGridTrack* tmpl_rows =
        gravity_css_grid_rows_for_node(styles, cbox.dom_node, &tmpl_row_count);
    size_t auto_col_count = 0U;
    const GravityCssGridTrack* auto_cols =
        gravity_css_grid_auto_cols_for_node(styles, cbox.dom_node, &auto_col_count);
    size_t auto_row_count = 0U;
    const GravityCssGridTrack* auto_rows =
        gravity_css_grid_auto_rows_for_node(styles, cbox.dom_node, &auto_row_count);

    for (size_t c = 0U; c < tmpl_col_count; ++c) {
        out_model.cols.push_back(GridTrackSpec{tmpl_cols[c].min_size, tmpl_cols[c].max_size, tmpl_cols[c].is_minmax});
    }
    if (cex != nullptr && cex->grid_col_auto_repeat_mode != 0U) {
        out_model.col_auto_fill = (cex->grid_col_auto_repeat_mode == 1U);
        out_model.col_auto_fit = (cex->grid_col_auto_repeat_mode == 2U);
        const GravityCssGridTrack& rep = cex->grid_col_auto_repeat_track;
        float min_px = resolve_length_px(rep.min_size, avail_width, 50.0F);
        if (min_px < 1.0F && rep.is_minmax) min_px = resolve_length_px(rep.max_size, avail_width, 50.0F);
        min_px = std::max(1.0F, min_px);
        const float unit = min_px + out_model.col_gap;
        const size_t reps = std::clamp<size_t>(
            avail_width > 0.0F ? static_cast<size_t>(std::floor((avail_width + out_model.col_gap) / unit)) : 1U,
            1U, static_cast<size_t>(GRAVITY_CSS_MAX_INLINE_TRACKS));
        for (size_t r = 0U; r < reps; ++r) {
            out_model.cols.push_back(GridTrackSpec{rep.min_size, rep.max_size, rep.is_minmax});
        }
    }
    for (size_t r = 0U; r < tmpl_row_count; ++r) {
        out_model.rows.push_back(GridTrackSpec{tmpl_rows[r].min_size, tmpl_rows[r].max_size, tmpl_rows[r].is_minmax});
    }

    const size_t explicit_cols = std::max<size_t>(1U, out_model.cols.size());
    const size_t explicit_rows = std::max<size_t>(1U, out_model.rows.size());
    const bool col_flow = cex != nullptr && cex->grid_auto_flow_column;
    const bool dense = cbox.style.grid_auto_flow_dense;

    std::vector<GravityBoxId> children;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& br = tree->boxes[ch];
        if (is_out_of_flow(br)) {
            if (collect_oof) {
                tree->boxes[ch].static_pos_x = cbox.content_box.x;
                tree->boxes[ch].static_pos_y = cbox.content_box.y;
                tree->boxes[ch].has_static_pos = true;
                if (!tree->boxes[ch].oof_queued) {
                    tree->boxes[ch].oof_queued = true;
                    tree->deferred_oof_boxes.push_back(ch);
                }
                out_model.oof_children.push_back(ch);
            }
            continue;
        }
        children.push_back(ch);
    }

    std::vector<std::vector<bool>> occupied;
    size_t max_c_bound = out_model.cols.size();
    auto ensure_cell = [&](size_t r, size_t c) {
        if (c + 1U > max_c_bound) {
            max_c_bound = c + 1U;
            for (auto& row_vec : occupied) row_vec.resize(max_c_bound, false);
        }
        if (r + 1U > occupied.size()) {
            occupied.resize(r + 1U, std::vector<bool>(std::max<size_t>(1U, max_c_bound), false));
        }
        if (occupied[r].size() < max_c_bound) occupied[r].resize(max_c_bound, false);
    };
    auto can_place = [&](size_t r, size_t c, size_t rs, size_t cs, size_t max_cols_limit) -> bool {
        if (max_cols_limit > 0U && c + cs > max_cols_limit) return false;
        ensure_cell(r + rs - 1U, c + cs - 1U);
        for (size_t rr = r; rr < r + rs; ++rr) {
            for (size_t cc = c; cc < c + cs; ++cc) {
                if (occupied[rr][cc]) return false;
            }
        }
        return true;
    };
    auto mark_placed = [&](size_t r, size_t c, size_t rs, size_t cs) {
        ensure_cell(r + rs - 1U, c + cs - 1U);
        for (size_t rr = r; rr < r + rs; ++rr) {
            for (size_t cc = c; cc < c + cs; ++cc) occupied[rr][cc] = true;
        }
    };

    auto resolve_span_and_start = [](int32_t raw_start, int32_t raw_end, bool end_is_span,
                                     size_t explicit_count, size_t& out_start, size_t& out_span,
                                     bool& has_explicit_start) {
        has_explicit_start = (raw_start > 0 || raw_start < 0);
        int32_t s = raw_start;
        if (s < 0) s = static_cast<int32_t>(explicit_count + 1) + s + 1;
        out_start = s > 0 ? static_cast<size_t>(s - 1) : 0U;

        out_span = 1U;
        if (end_is_span && raw_end < 0) {
            out_span = static_cast<size_t>(-raw_end);
        } else if (raw_end != 0) {
            int32_t e = raw_end;
            if (e < 0) e = static_cast<int32_t>(explicit_count + 1) + e + 1;
            if (s > 0 && e > s) out_span = static_cast<size_t>(e - s);
            else if (!has_explicit_start && e > 1) out_start = static_cast<size_t>(e - 2);
        }
        out_span = std::max<size_t>(1U, out_span);
    };

    size_t cursor_r = 0U;
    size_t cursor_c = 0U;
    const size_t col_limit_for_row_flow = col_flow ? 0U : explicit_cols;

    for (const GravityBoxId ch : children) {
        const BoxRecord& b = tree->boxes[ch];
        const GravityComputedStyleExt* iex = box_ext(tree, ch);
        const bool cs_span = iex != nullptr ? iex->grid_col_end_is_span : (b.style.grid_col_end < 0);
        const bool rs_span = iex != nullptr ? iex->grid_row_end_is_span : (b.style.grid_row_end < 0);

        size_t req_c = 0U, req_cs = 1U, req_r = 0U, req_rs = 1U;
        bool has_c = false, has_r = false;
        resolve_span_and_start(b.style.grid_col_start, b.style.grid_col_end, cs_span, explicit_cols,
                               req_c, req_cs, has_c);
        resolve_span_and_start(b.style.grid_row_start, b.style.grid_row_end, rs_span, explicit_rows,
                               req_r, req_rs, has_r);

        GridPlacedItem gi;
        gi.box = ch;
        gi.col_span = req_cs;
        gi.row_span = req_rs;
        gi.intr = compute_intrinsic_sizes(tree, ch, opts);

        if (has_c && has_r) {
            gi.col = req_c;
            gi.row = req_r;
        } else if (has_c) {
            gi.col = req_c;
            size_t r = 0U;
            while (!can_place(r, gi.col, gi.row_span, gi.col_span, 0U)) ++r;
            gi.row = r;
        } else if (has_r) {
            gi.row = req_r;
            size_t c = 0U;
            while (!can_place(gi.row, c, gi.row_span, gi.col_span, 0U)) ++c;
            gi.col = c;
        } else if (col_flow) {
            const size_t row_lim = explicit_rows;
            size_t sr = dense ? 0U : cursor_r;
            size_t sc = dense ? 0U : cursor_c;
            while (!can_place(sr, sc, gi.row_span, gi.col_span, 0U)) {
                ++sr;
                if (sr + gi.row_span > row_lim) {
                    sr = 0U;
                    ++sc;
                }
            }
            gi.row = sr;
            gi.col = sc;
            if (!dense) {
                cursor_r = sr + gi.row_span;
                cursor_c = sc;
                if (cursor_r >= row_lim) {
                    cursor_r = 0U;
                    ++cursor_c;
                }
            }
        } else {
            size_t sr = dense ? 0U : cursor_r;
            size_t sc = dense ? 0U : cursor_c;
            const size_t lim = std::max(col_limit_for_row_flow, gi.col_span);
            while (!can_place(sr, sc, gi.row_span, gi.col_span, lim)) {
                ++sc;
                if (sc + gi.col_span > lim) {
                    sc = 0U;
                    ++sr;
                }
            }
            gi.row = sr;
            gi.col = sc;
            if (!dense) {
                cursor_r = sr;
                cursor_c = sc + gi.col_span;
                if (cursor_c >= lim) {
                    cursor_c = 0U;
                    ++cursor_r;
                }
            }
        }
        mark_placed(gi.row, gi.col, gi.row_span, gi.col_span);
        out_model.placed.push_back(gi);
    }

    size_t final_cols = std::max<size_t>(1U, out_model.cols.size());
    size_t final_rows = std::max<size_t>(1U, out_model.rows.size());
    for (const GridPlacedItem& gi : out_model.placed) {
        final_cols = std::max(final_cols, gi.col + gi.col_span);
        final_rows = std::max(final_rows, gi.row + gi.row_span);
    }
    while (out_model.cols.size() < final_cols) {
        if (auto_col_count > 0U) {
            const GravityCssGridTrack& ac = auto_cols[(out_model.cols.size() - tmpl_col_count) % auto_col_count];
            out_model.cols.push_back(GridTrackSpec{ac.min_size, ac.max_size, ac.is_minmax});
        } else {
            const GravityCssLength fallback = (tmpl_col_count == 0U && col_flow)
                                                  ? GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F}
                                                  : GravityCssLength{GRAVITY_LEN_FR, 1.0F, 0.0F};
            out_model.cols.push_back(GridTrackSpec{fallback, fallback, false});
        }
    }
    while (out_model.rows.size() < final_rows) {
        if (auto_row_count > 0U) {
            const GravityCssGridTrack& ar = auto_rows[(out_model.rows.size() - tmpl_row_count) % auto_row_count];
            out_model.rows.push_back(GridTrackSpec{ar.min_size, ar.max_size, ar.is_minmax});
        } else {
            const GravityCssLength auto_len{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            out_model.rows.push_back(GridTrackSpec{auto_len, auto_len, false});
        }
    }
}

} /* namespace */

IntrinsicSizes compute_grid_intrinsic_sizes(const GravityLayoutTree* tree,
                                            GravityBoxId grid_box,
                                            const GravityLayoutOptions& opts) {
    IntrinsicSizes res{};
    if (tree == nullptr || grid_box == GRAVITY_BOX_INVALID) return res;
    GridModel model;
    build_grid_model(const_cast<GravityLayoutTree*>(tree), tree->styles, grid_box, 0.0F, 0.0F, opts,
                     false, model);
    const size_t num_cols = model.cols.size();
    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);

    for (size_t c = 0U; c < num_cols; ++c) {
        const GridTrackSpec& tr = model.cols[c];
        float intr_mn = 0.0F, intr_mx = 0.0F;
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.col == c && gi.col_span == 1U) {
                const GravityEdgeSizes gim = resolve_edges_px(tree->boxes[gi.box].style.margin, 0.0F);
                const float mw = gim.left + gim.right;
                intr_mn = std::max(intr_mn, gi.intr.min_content_width + mw);
                intr_mx = std::max(intr_mx, gi.intr.max_content_width + mw);
            }
        }
        if (tr.min_len.unit == GRAVITY_LEN_PX) col_min[c] = tr.min_len.value;
        else if (tr.min_len.unit == GRAVITY_LEN_FR) col_min[c] = intr_mn;
        else col_min[c] = eval_track_min_px(tr, 0.0F, intr_mn, intr_mx);

        const GravityCssLength& mxl = tr.is_minmax ? tr.max_len : tr.min_len;
        if (mxl.unit == GRAVITY_LEN_PX) col_max[c] = mxl.value;
        else if (mxl.unit == GRAVITY_LEN_FR || mxl.unit == GRAVITY_LEN_AUTO ||
                 mxl.unit == GRAVITY_LEN_MAX_CONTENT) {
            col_max[c] = std::max(col_min[c], intr_mx);
        } else {
            col_max[c] = std::max(col_min[c], eval_track_max_px(tr, 0.0F, intr_mn, intr_mx));
        }
    }
    const float gap_sum = model.col_gap * static_cast<float>(num_cols > 0U ? num_cols - 1U : 0U);
    float max_fr_ratio = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        const float fw = track_fr(model.cols[c]);
        if (fw > 0.0F) max_fr_ratio = std::max(max_fr_ratio, col_max[c] / fw);
    }
    res.min_content_width = gap_sum;
    res.max_content_width = gap_sum;
    for (size_t c = 0U; c < num_cols; ++c) {
        res.min_content_width += col_min[c];
        const float fw = track_fr(model.cols[c]);
        res.max_content_width += (fw > 0.0F) ? std::max(col_max[c], fw * max_fr_ratio) : col_max[c];
    }
    const GravityEdgeSizes pad = resolve_edges_px(tree->boxes[grid_box].style.padding, 0.0F);
    const GravityEdgeSizes brd = resolve_edges_px(tree->boxes[grid_box].style.border_width, 0.0F);
    const float chrome = pad.left + pad.right + brd.left + brd.right;
    res.min_content_width += chrome;
    res.max_content_width += chrome;
    return res;
}

void layout_flex_container(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height) {
    const BoxRecord cbox = tree->boxes[container];
    const bool is_row = (cbox.style.flex_direction == GRAVITY_FLEX_ROW ||
                         cbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
    const bool is_reverse = (cbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE ||
                             cbox.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
    const bool has_definite_main = is_row ? true : has_definite_height;
    float wrap_max_main = kInfinitySize;
    bool has_wrap_max_main = false;
    if (!is_row && cbox.style.max_height.unit != GRAVITY_LEN_NONE &&
        cbox.style.max_height.unit != GRAVITY_LEN_AUTO &&
        (has_definite_height ||
         (cbox.style.max_height.unit != GRAVITY_LEN_PERCENT &&
          cbox.style.max_height.unit != GRAVITY_LEN_CALC))) {
        const GravityEdgeSizes cpad = resolve_edges_px(cbox.style.padding, content_width);
        const GravityEdgeSizes cbrd = resolve_edges_px(cbox.style.border_width, content_width);
        const float cv_chrome = cpad.top + cpad.bottom + cbrd.top + cbrd.bottom;
        wrap_max_main = resolve_box_prop_px(tree, container, "max-height", cbox.style.max_height,
                                            has_definite_height ? content_height : 0.0F, kInfinitySize);
        if (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX && wrap_max_main < kInfinitySize) {
            wrap_max_main = std::max(0.0F, wrap_max_main - cv_chrome);
        }
        has_wrap_max_main = (wrap_max_main < kInfinitySize);
    }
    const float main_gap =
        resolve_box_prop_px(tree, container, is_row ? "column-gap" : "row-gap",
                            is_row ? cbox.style.column_gap : cbox.style.row_gap,
                            is_row ? content_width : content_height, 0.0F);
    const float cross_gap =
        resolve_box_prop_px(tree, container, is_row ? "row-gap" : "column-gap",
                            is_row ? cbox.style.row_gap : cbox.style.column_gap,
                            is_row ? content_height : content_width, 0.0F);
    const float avail_main = is_row ? content_width : (has_definite_height ? content_height : 0.0F);
    const float wrap_limit_main =
        has_definite_main ? (has_wrap_max_main ? std::min(avail_main, wrap_max_main) : avail_main)
                          : (has_wrap_max_main ? wrap_max_main : 0.0F);
    const bool has_wrap_limit = (has_definite_main || has_wrap_max_main) && (wrap_limit_main > 0.0F);

    std::vector<GravityBoxId> children;
    std::vector<GravityBoxId> oof_children;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& br = tree->boxes[ch];
        if (is_out_of_flow(br)) {
            tree->boxes[ch].static_pos_x = cbox.content_box.x;
            tree->boxes[ch].static_pos_y = cbox.content_box.y;
            tree->boxes[ch].has_static_pos = true;
            oof_children.push_back(ch);
            if (!tree->boxes[ch].oof_queued) {
                tree->boxes[ch].oof_queued = true;
                tree->deferred_oof_boxes.push_back(ch);
            }
            continue;
        }
        children.push_back(ch);
    }
    std::stable_sort(children.begin(), children.end(), [&](GravityBoxId a, GravityBoxId b) {
        return tree->boxes[a].style.order < tree->boxes[b].style.order;
    });

    if (children.empty()) {
        out_used_height = 0.0F;
        const float flex_h = has_definite_height ? content_height : out_used_height;
        const GravityRect align_r{cbox.content_box.x, cbox.content_box.y, content_width, flex_h};
        for (const GravityBoxId och : oof_children) {
            if (tree->boxes[och].style.position == GRAVITY_POSITION_ABSOLUTE) {
                tree->boxes[och].oof_align_rect = align_r;
                tree->boxes[och].has_oof_align_rect = true;
            }
        }
        return;
    }

    std::vector<FlexItem> items;
    items.reserve(children.size());
    for (const GravityBoxId ch : children) {
        BoxRecord& b = tree->boxes[ch];
        const GravityComputedStyleExt* ex = box_ext(tree, ch);
        b.padding = resolve_edges_px(b.style.padding, content_width);
        b.border = resolve_edges_px(b.style.border_width, content_width);
        b.margin = resolve_edges_px(b.style.margin, content_width);

        FlexItem it;
        it.box = ch;
        it.grow = b.style.flex_grow;
        it.shrink = b.style.flex_shrink;
        if (is_row) {
            it.margin_main_start_auto = (b.style.margin.left.unit == GRAVITY_LEN_AUTO);
            it.margin_main_end_auto = (b.style.margin.right.unit == GRAVITY_LEN_AUTO);
            it.margin_cross_start_auto = (b.style.margin.top.unit == GRAVITY_LEN_AUTO);
            it.margin_cross_end_auto = (b.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
        } else {
            it.margin_main_start_auto = (b.style.margin.top.unit == GRAVITY_LEN_AUTO);
            it.margin_main_end_auto = (b.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
            it.margin_cross_start_auto = (b.style.margin.left.unit == GRAVITY_LEN_AUTO);
            it.margin_cross_end_auto = (b.style.margin.right.unit == GRAVITY_LEN_AUTO);
        }
        it.content_main_chrome =
            is_row ? (b.padding.left + b.padding.right + b.border.left + b.border.right)
                   : (b.padding.top + b.padding.bottom + b.border.top + b.border.bottom);
        it.outer_main_chrome =
            it.content_main_chrome +
            (is_row ? (b.margin.left + b.margin.right) : (b.margin.top + b.margin.bottom));
        it.outer_cross_chrome =
            is_row ? (b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                      b.margin.top + b.margin.bottom)
                   : (b.padding.left + b.padding.right + b.border.left + b.border.right +
                      b.margin.left + b.margin.right);

        const bool has_explicit_basis =
            (b.style.flex_basis.unit != GRAVITY_LEN_AUTO && b.style.flex_basis.unit != GRAVITY_LEN_NONE);
        const GravityCssLength basis_len =
            has_explicit_basis ? b.style.flex_basis : (is_row ? b.style.width : b.style.height);
        const char* basis_prop =
            has_explicit_basis ? "flex-basis" : (is_row ? "width" : "height");

        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, ch, opts);
        const bool basis_is_pct_indef =
            !has_definite_main &&
            (basis_len.unit == GRAVITY_LEN_PERCENT || basis_len.unit == GRAVITY_LEN_CALC);
        float measured_col_auto_h = 0.0F;
        if (!basis_is_pct_indef &&
            basis_len.unit != GRAVITY_LEN_AUTO && basis_len.unit != GRAVITY_LEN_NONE) {
            float bm = resolve_box_prop_px(tree, ch, basis_prop, basis_len, avail_main, 0.0F);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                bm = std::max(0.0F, bm - it.content_main_chrome);
            }
            it.base_main = bm;
            if (!is_row && b.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE &&
                b.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE) {
                const GravityCssLength sv_h = tree->boxes[ch].style.height;
                tree->boxes[ch].style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                FloatTracker fl_tmp;
                layout_box_node(tree, styles, ch, content_width, content_height, false, opts,
                                depth + 1U, &fl_tmp, 0.0F, nullptr);
                measured_col_auto_h = tree->boxes[ch].content_box.height;
                tree->boxes[ch].style.height = sv_h;
            }
        } else {
            FloatTracker fl_tmp;
            const bool col_wrap_auto_w =
                (!is_row && cbox.style.flex_wrap != GRAVITY_FLEX_NOWRAP &&
                 (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE));
            layout_box_node(tree, styles, ch, content_width, content_height,
                            !is_row && !col_wrap_auto_w, opts, depth + 1U, &fl_tmp, 0.0F, nullptr);
            measured_col_auto_h = tree->boxes[ch].content_box.height;
            it.base_main = is_row ? std::max(0.0F, intr.max_content_width - it.content_main_chrome)
                                  : measured_col_auto_h;
        }

        const GravityCssLength min_l = is_row ? b.style.min_width : b.style.min_height;
        const GravityCssLength max_l = is_row ? b.style.max_width : b.style.max_height;
        const bool has_explicit_min =
            ex != nullptr ? (is_row ? ex->has_explicit_min_width : ex->has_explicit_min_height) : false;
        if (max_l.unit == GRAVITY_LEN_PX || max_l.unit == GRAVITY_LEN_PERCENT ||
            max_l.unit == GRAVITY_LEN_CALC) {
            float mx = resolve_box_prop_px(tree, ch, is_row ? "max-width" : "max-height", max_l,
                                           avail_main, kInfinitySize);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                mx = std::max(0.0F, mx - it.content_main_chrome);
            }
            it.max_main = mx;
        }
        if (has_explicit_min && min_l.unit != GRAVITY_LEN_AUTO && min_l.unit != GRAVITY_LEN_NONE) {
            float mm = resolve_box_prop_px(tree, ch, is_row ? "min-width" : "min-height", min_l,
                                           avail_main, 0.0F);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                mm = std::max(0.0F, mm - it.content_main_chrome);
            }
            it.min_main = mm;
        } else if (!has_explicit_min &&
                   b.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
                   b.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
            const IntrinsicSizes content_intr =
                (is_row && b.style.width.unit == GRAVITY_LEN_PX)
                    ? compute_intrinsic_sizes(tree, ch, opts, true)
                    : intr;
            float content_sugg =
                is_row ? std::max(0.0F, content_intr.min_content_width - it.content_main_chrome)
                       : std::max(0.0F, measured_col_auto_h);
            const GravityComputedStyleExt* iex_min = box_ext(tree, ch);
            const float item_ratio =
                (iex_min != nullptr && iex_min->has_aspect_ratio && iex_min->aspect_ratio > 0.0F)
                    ? iex_min->aspect_ratio
                    : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                           ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                           : 0.0F);
            if (item_ratio > 0.0F) {
                const GravityCssLength cross_min_l = is_row ? b.style.min_height : b.style.min_width;
                const GravityCssLength cross_max_l = is_row ? b.style.max_height : b.style.max_width;
                const GravityCssLength cross_sz_l = is_row ? b.style.height : b.style.width;
                const float cross_basis = is_row ? (has_definite_height ? content_height : 0.0F) : content_width;
                const float cross_intr_h = b.has_intrinsic_hint ? b.intrinsic_hint_h : content_sugg / item_ratio;
                const float cross_intr_w = b.has_intrinsic_hint ? b.intrinsic_hint_w : content_sugg;
                const float raw_cross = (cross_sz_l.unit == GRAVITY_LEN_PX ||
                                         (cross_sz_l.unit == GRAVITY_LEN_PERCENT && cross_basis > 0.0F))
                                            ? resolve_box_prop_px(tree, ch, is_row ? "height" : "width",
                                                                  cross_sz_l, cross_basis, 0.0F)
                                            : (is_row ? cross_intr_h : cross_intr_w);
                float cmin = 0.0F;
                if (cross_min_l.unit == GRAVITY_LEN_PX ||
                    (cross_min_l.unit == GRAVITY_LEN_PERCENT && cross_basis > 0.0F)) {
                    cmin = resolve_box_prop_px(tree, ch, is_row ? "min-height" : "min-width",
                                               cross_min_l, cross_basis, 0.0F);
                }
                float cmax = kInfinitySize;
                if (cross_max_l.unit == GRAVITY_LEN_PX ||
                    (cross_max_l.unit == GRAVITY_LEN_PERCENT && cross_basis > 0.0F)) {
                    cmax = resolve_box_prop_px(tree, ch, is_row ? "max-height" : "max-width",
                                               cross_max_l, cross_basis, kInfinitySize);
                }
                const float eff_cross = std::clamp(raw_cross, cmin, std::max(cmin, cmax));
                const float transferred = is_row ? (eff_cross * item_ratio) : (eff_cross / item_ratio);
                const bool has_cross_constraint =
                    (cmin > 0.0F || cmax < kInfinitySize || cross_sz_l.unit == GRAVITY_LEN_PX ||
                     (cross_sz_l.unit == GRAVITY_LEN_PERCENT && cross_basis > 0.0F));
                if (has_cross_constraint) {
                    content_sugg = transferred;
                } else {
                    content_sugg = std::min(content_sugg, transferred);
                }
            }
            const GravityCssLength main_sz_l = is_row ? b.style.width : b.style.height;
            if (main_sz_l.unit == GRAVITY_LEN_PX ||
                ((main_sz_l.unit == GRAVITY_LEN_PERCENT || main_sz_l.unit == GRAVITY_LEN_CALC) &&
                 has_definite_main && avail_main > 0.0F)) {
                float spec_m = resolve_box_prop_px(tree, ch, is_row ? "width" : "height", main_sz_l,
                                                   avail_main, content_sugg);
                if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    spec_m = std::max(0.0F, spec_m - it.content_main_chrome);
                }
                content_sugg = std::min(content_sugg, spec_m);
            }
            it.min_main = std::min(content_sugg, it.max_main);
        } else {
            it.min_main = 0.0F;
        }
        items.push_back(it);
    }

    bool any_collapsed = false;
    std::vector<FlexLine> lines;
    float total_cross = 0.0F;
    float container_cross = 0.0F;
    float cross_start_off = 0.0F;
    float cross_step_gap = cross_gap;

    for (int vis_pass = 0; vis_pass < 2; ++vis_pass) {
        lines.clear();
        if (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP || !has_wrap_limit) {
            lines.push_back(FlexLine{0U, items.size(), 0.0F});
        } else {
            size_t start = 0U;
            float used = 0.0F;
            bool line_has_active = false;
            for (size_t i = 0U; i < items.size(); ++i) {
                const float item_main =
                    items[i].is_collapsed ? 0.0F : (items[i].base_main + items[i].outer_main_chrome);
                const float gap_add = (!items[i].is_collapsed && line_has_active) ? main_gap : 0.0F;
                if (i > start && line_has_active && !items[i].is_collapsed &&
                    used + gap_add + item_main > wrap_limit_main + kEps) {
                    lines.push_back(FlexLine{start, i - start, 0.0F});
                    start = i;
                    used = item_main;
                    line_has_active = true;
                } else {
                    used += gap_add + item_main;
                    if (!items[i].is_collapsed) line_has_active = true;
                }
            }
            if (start < items.size()) {
                lines.push_back(FlexLine{start, items.size() - start, 0.0F});
            }
        }

        total_cross = 0.0F;
        for (size_t li = 0U; li < lines.size(); ++li) {
            FlexLine& ln = lines[li];
            size_t active_cnt = 0U;
            for (size_t i = 0U; i < ln.count; ++i) {
                if (!items[ln.start_idx + i].is_collapsed) ++active_cnt;
            }
            const float resolve_avail = has_definite_main ? avail_main : wrap_limit_main;
            const float line_avail_main =
                std::max(0.0F, resolve_avail - main_gap * static_cast<float>(active_cnt > 1U ? active_cnt - 1U : 0U));
            resolve_flex_line_lengths(items, ln.start_idx, ln.count, line_avail_main,
                                      has_definite_main || has_wrap_max_main);

            for (size_t i = 0U; i < ln.count; ++i) {
                FlexItem& it = items[ln.start_idx + i];
                if (it.is_collapsed) {
                    it.target_main = 0.0F;
                    it.cross_size = it.strut_cross;
                    tree->boxes[it.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
                    update_border_box_from_content(tree->boxes[it.box]);
                    ln.cross_size = std::max(ln.cross_size, it.cross_size);
                    continue;
                }
                BoxRecord& b = tree->boxes[it.box];
                b.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
                const GravityCssLength saved_w = b.style.width;
                const GravityCssLength saved_h = b.style.height;
                const bool is_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                if (is_row) {
                    b.style.width = GravityCssLength{
                        GRAVITY_LEN_PX, is_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                } else if (has_definite_main || saved_h.unit == GRAVITY_LEN_PX) {
                    b.style.height = GravityCssLength{
                        GRAVITY_LEN_PX, is_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                }
                FloatTracker fl_tmp;
                const bool col_wrap_auto_w =
                    (!is_row && cbox.style.flex_wrap != GRAVITY_FLEX_NOWRAP &&
                     (saved_w.unit == GRAVITY_LEN_AUTO || saved_w.unit == GRAVITY_LEN_NONE));
                layout_box_node(tree, styles, it.box, is_row ? it.target_main : content_width,
                                is_row ? content_height : it.target_main, !col_wrap_auto_w,
                                opts, depth + 1U, &fl_tmp, 0.0F, nullptr);
                tree->boxes[it.box].style.width = saved_w;
                tree->boxes[it.box].style.height = saved_h;

                if (!is_row && !has_definite_main) {
                    it.target_main = tree->boxes[it.box].content_box.height;
                }
                const BoxRecord& fb = tree->boxes[it.box];
                it.cross_size = is_row
                                    ? (fb.border_box.height + fb.margin.top + fb.margin.bottom)
                                    : (fb.border_box.width + fb.margin.left + fb.margin.right);
                ln.cross_size = std::max(ln.cross_size, it.cross_size);
            }
            if (is_row) {
                /* CSS Flexbox §9.4: baseline-aligned row items increase line cross size to fit ascent+descent */
                float max_over = 0.0F;
                float max_under = 0.0F;
                bool any_base = false;
                for (size_t i = 0U; i < ln.count; ++i) {
                    const FlexItem& it = items[ln.start_idx + i];
                    if (it.is_collapsed || it.margin_cross_start_auto || it.margin_cross_end_auto) {
                        continue;
                    }
                    const BoxRecord& fb = tree->boxes[it.box];
                    const GravityCssAlign ra =
                        fb.style.has_align_self ? fb.style.align_self : cbox.style.align_items;
                    if (ra != GRAVITY_ALIGN_BASELINE) continue;
                    const float b_off =
                        fb.margin.top + compute_box_baseline_offset(tree, it.box, false, nullptr);
                    max_over = std::max(max_over, b_off);
                    max_under = std::max(max_under, std::max(0.0F, it.cross_size - b_off));
                    any_base = true;
                }
                if (any_base) {
                    ln.cross_size = std::max(ln.cross_size, max_over + max_under);
                }
            }
            total_cross += ln.cross_size;
            if (li > 0U) total_cross += cross_gap;
        }

        container_cross = is_row ? (has_definite_height ? content_height : total_cross) : content_width;
        cross_start_off = 0.0F;
        cross_step_gap = cross_gap;
        const bool wrap_rev = (cbox.style.flex_wrap == GRAVITY_FLEX_WRAP_REVERSE);
        const bool definite_cross = is_row ? has_definite_height : true;
        if (lines.size() == 1U && (definite_cross || container_cross > lines[0].cross_size)) {
            lines[0].cross_size = container_cross;
            total_cross = container_cross;
        } else if (lines.size() > 1U && container_cross > total_cross) {
            if (cbox.style.align_content == GRAVITY_ALIGN_STRETCH) {
                const float add_each = (container_cross - total_cross) / static_cast<float>(lines.size());
                for (FlexLine& ln : lines) ln.cross_size += add_each;
                total_cross = container_cross;
            } else {
                compute_just_offsets(mirror_align_for_reverse(cbox.style.align_content, wrap_rev),
                                     container_cross - total_cross, lines.size(),
                                     cross_gap, cross_start_off, cross_step_gap);
            }
        }

        if (vis_pass == 0) {
            for (const FlexLine& ln : lines) {
                for (size_t i = 0U; i < ln.count; ++i) {
                    FlexItem& it = items[ln.start_idx + i];
                    if (tree->boxes[it.box].style.visibility == GRAVITY_VISIBILITY_COLLAPSE) {
                        it.is_collapsed = true;
                        it.strut_cross = ln.cross_size;
                        it.base_main = 0.0F;
                        it.min_main = 0.0F;
                        it.max_main = 0.0F;
                        it.grow = 0.0F;
                        it.shrink = 0.0F;
                        it.content_main_chrome = 0.0F;
                        it.outer_main_chrome = 0.0F;
                        it.outer_cross_chrome = 0.0F;
                        any_collapsed = true;
                    }
                }
            }
        }
        if (!any_collapsed) break;
    }

    const bool wrap_reverse = (cbox.style.flex_wrap == GRAVITY_FLEX_WRAP_REVERSE);
    const bool col_rtl_cross = (!is_row && cbox.style.direction == GRAVITY_DIRECTION_RTL);
    const bool visual_reverse =
        is_row ? (is_reverse != (cbox.style.direction == GRAVITY_DIRECTION_RTL)) : is_reverse;
    float cur_cross = (is_row ? cbox.content_box.y : cbox.content_box.x) + cross_start_off;
    float max_line_main_used = 0.0F;
    for (size_t li = 0U; li < lines.size(); ++li) {
        const FlexLine& ln = wrap_reverse ? lines[lines.size() - 1U - li] : lines[li];
        const float line_cross_origin =
            col_rtl_cross ? (cbox.content_box.x + content_width - (cur_cross - cbox.content_box.x) - ln.cross_size)
                          : cur_cross;
        size_t active_cnt = 0U;
        for (size_t i = 0U; i < ln.count; ++i) {
            if (!items[ln.start_idx + i].is_collapsed) ++active_cnt;
        }
        float used_main = main_gap * static_cast<float>(active_cnt > 1U ? active_cnt - 1U : 0U);
        size_t auto_main_margins = 0U;
        for (size_t i = 0U; i < ln.count; ++i) {
            const FlexItem& it = items[ln.start_idx + i];
            if (it.is_collapsed) continue;
            used_main += it.target_main + it.outer_main_chrome;
            if (it.margin_main_start_auto) ++auto_main_margins;
            if (it.margin_main_end_auto) ++auto_main_margins;
        }
        max_line_main_used = std::max(max_line_main_used, used_main);

        const float free_main = has_definite_main ? std::max(0.0F, avail_main - used_main) : 0.0F;
        const float auto_m_share =
            auto_main_margins > 0U ? (free_main / static_cast<float>(auto_main_margins)) : 0.0F;

        float main_off = 0.0F;
        float step_gap = main_gap;
        const GravityComputedStyleExt* cont_ext = box_ext(tree, container);
        const bool just_phys_lr =
            cont_ext != nullptr &&
            ((cont_ext->justify_content_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U);
        if (auto_main_margins == 0U) {
            GravityCssAlign eff_just = cbox.style.justify_content;
            if (is_row && just_phys_lr) {
                /* CSS Box Alignment 3 §4.1: left/right are physical and unaffected by row-reverse/rtl */
            } else {
                if (!is_row && just_phys_lr) eff_just = GRAVITY_ALIGN_FLEX_START;
                eff_just = mirror_align_for_reverse(eff_just, visual_reverse);
            }
            compute_just_offsets(eff_just, free_main, active_cnt, main_gap, main_off, step_gap);
        }

        const bool cross_rev = (col_rtl_cross != wrap_reverse);
        auto item_cross_baseline_from_min = [&](GravityBoxId item_id, const BoxRecord& b,
                                                float item_cross_outer) noexcept -> float {
            if (is_row) {
                return b.margin.top + compute_box_baseline_offset(tree, item_id, false, nullptr);
            }
            /* CSS Flexbox 1 §8.3 / Box Align 3 §8.2: horizontal-tb items in column flex synthesize
             * cross-axis baseline along their inline-start edge (margin-left LTR, margin-right RTL). */
            return (b.style.direction == GRAVITY_DIRECTION_RTL) ? item_cross_outer : 0.0F;
        };
        float line_max_base_dist = 0.0F;
        for (size_t k = 0U; k < ln.count; ++k) {
            const FlexItem& it = items[ln.start_idx + k];
            if (it.is_collapsed || it.margin_cross_start_auto || it.margin_cross_end_auto) continue;
            const BoxRecord& b = tree->boxes[it.box];
            const GravityCssAlign raw_align =
                b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
            if (raw_align != GRAVITY_ALIGN_BASELINE) continue;
            const float item_cross = is_row ? (b.border_box.height + b.margin.top + b.margin.bottom)
                                            : (b.border_box.width + b.margin.left + b.margin.right);
            const float b_from_min = item_cross_baseline_from_min(it.box, b, item_cross);
            const float dist_start = cross_rev ? (item_cross - b_from_min) : b_from_min;
            line_max_base_dist = std::max(line_max_base_dist, dist_start);
        }

        float cur_main = (is_row ? cbox.content_box.x : cbox.content_box.y) + main_off;
        size_t active_seen = 0U;
        for (size_t k = 0U; k < ln.count; ++k) {
            const size_t idx = visual_reverse ? (ln.start_idx + ln.count - 1U - k) : (ln.start_idx + k);
            const FlexItem& it = items[idx];
            BoxRecord& b = tree->boxes[it.box];
            if (it.is_collapsed) {
                const float c_x = is_row ? cur_main : line_cross_origin;
                const float c_y = is_row ? line_cross_origin : cur_main;
                shift_box_subtree(tree, it.box, c_x - b.border_box.x, c_y - b.border_box.y);
                continue;
            }
            if (active_seen > 0U) cur_main += step_gap;
            ++active_seen;

            if (it.margin_main_start_auto) {
                if (is_row) b.margin.left = auto_m_share;
                else b.margin.top = auto_m_share;
            }
            if (it.margin_main_end_auto) {
                if (is_row) b.margin.right = auto_m_share;
                else b.margin.bottom = auto_m_share;
            }

            const GravityCssAlign align =
                mirror_align_for_reverse(
                    b.style.has_align_self ? b.style.align_self : cbox.style.align_items,
                    cross_rev);

            if (align == GRAVITY_ALIGN_STRETCH &&
                !it.margin_cross_start_auto && !it.margin_cross_end_auto &&
                ((is_row && b.style.height.unit == GRAVITY_LEN_AUTO) ||
                 (!is_row && b.style.width.unit == GRAVITY_LEN_AUTO))) {
                const float stretched = std::max(0.0F, ln.cross_size - it.outer_cross_chrome);
                if (is_row) b.content_box.height = stretched;
                else b.content_box.width = stretched;
                update_border_box_from_content(b);
            }

            const float item_cross = is_row ? (b.border_box.height + b.margin.top + b.margin.bottom)
                                            : (b.border_box.width + b.margin.left + b.margin.right);
            float cross_off = 0.0F;
            const float free_cross = std::max(0.0F, ln.cross_size - item_cross);
            if (it.margin_cross_start_auto && it.margin_cross_end_auto) {
                cross_off = free_cross * kHalf;
            } else if (it.margin_cross_start_auto) {
                cross_off = free_cross;
            } else if (!it.margin_cross_end_auto) {
                if (align == GRAVITY_ALIGN_FLEX_END) {
                    cross_off = free_cross;
                } else if (align == GRAVITY_ALIGN_CENTER) {
                    cross_off = free_cross * kHalf;
                } else if (align == GRAVITY_ALIGN_BASELINE) {
                    const float b_from_min = item_cross_baseline_from_min(it.box, b, item_cross);
                    cross_off = cross_rev ? (ln.cross_size - line_max_base_dist - b_from_min)
                                          : (line_max_base_dist - b_from_min);
                }
            }

            const float dst_bx =
                (is_row ? cur_main : (line_cross_origin + cross_off)) + b.margin.left;
            const float dst_by =
                (is_row ? (line_cross_origin + cross_off) : cur_main) + b.margin.top;
            shift_box_subtree(tree, it.box, dst_bx - b.border_box.x, dst_by - b.border_box.y);

            const float extra_m = (it.margin_main_start_auto ? auto_m_share : 0.0F) +
                                  (it.margin_main_end_auto ? auto_m_share : 0.0F);
            cur_main += it.target_main + it.outer_main_chrome + extra_m;
        }
        cur_cross += ln.cross_size + cross_step_gap;
    }

    if (is_row) {
        out_used_height = total_cross;
    } else {
        out_used_height = max_line_main_used;
    }
    {
        const float flex_h = has_definite_height ? content_height : out_used_height;
        const GravityRect align_r{cbox.content_box.x, cbox.content_box.y, content_width, flex_h};
        for (const GravityBoxId och : oof_children) {
            if (tree->boxes[och].style.position == GRAVITY_POSITION_ABSOLUTE) {
                tree->boxes[och].oof_align_rect = align_r;
                tree->boxes[och].has_oof_align_rect = true;
            }
        }
    }
}

void layout_grid_container(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height) {
    const BoxRecord cbox = tree->boxes[container];
    const GravityComputedStyleExt* cex = box_ext(tree, container);

    GridModel model;
    build_grid_model(tree, styles, container, content_width, content_height, opts, true, model);
    const size_t num_cols = model.cols.size();
    const size_t num_rows = model.rows.size();
    if (model.placed.empty() && model.oof_children.empty()) {
        out_used_height = 0.0F;
        return;
    }

    std::vector<float> col_widths(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    std::vector<bool> col_has_item(num_cols, false);
    for (const GridPlacedItem& gi : model.placed) {
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) col_has_item[c] = true;
    }
    std::vector<bool> col_collapsed(num_cols, false);
    size_t active_col_cnt = 0U;
    for (size_t c = 0U; c < num_cols; ++c) {
        col_collapsed[c] = (model.col_auto_fit && !col_has_item[c]);
        if (!col_collapsed[c]) ++active_col_cnt;
    }
    const size_t active_col_gaps = (active_col_cnt > 1U) ? (active_col_cnt - 1U) : 0U;

    float fixed_cols_w = model.col_gap * static_cast<float>(active_col_gaps);
    float total_fr_col = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
        float intr_mn = 0.0F, intr_mx = 0.0F;
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.col == c && gi.col_span == 1U) {
                const GravityEdgeSizes gim =
                    resolve_edges_px(tree->boxes[gi.box].style.margin, content_width);
                const float mw = gim.left + gim.right;
                intr_mn = std::max(intr_mn, gi.intr.min_content_width + mw);
                intr_mx = std::max(intr_mx, gi.intr.max_content_width + mw);
            }
        }
        const float fw = track_fr(model.cols[c]);
        if (fw > 0.0F) {
            total_fr_col += fw;
            col_widths[c] = eval_track_min_px(model.cols[c], content_width, intr_mn, intr_mx);
        } else {
            col_widths[c] = eval_track_min_px(model.cols[c], content_width, intr_mn, intr_mx);
            col_max[c] = std::max(col_widths[c], eval_track_max_px(model.cols[c], content_width, intr_mn, intr_mx));
            fixed_cols_w += col_widths[c];
        }
    }
    /* Distribute multi-column spanning item intrinsic sizes cleanly across unspanned fr/auto tracks */
    for (const GridPlacedItem& gi : model.placed) {
        if (gi.col_span <= 1U) continue;
        size_t span_gaps = 0U;
        bool prev_sp = false;
        float cur_span_min = 0.0F;
        float span_fr = 0.0F;
        size_t auto_cnt_sp = 0U;
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
            if (col_collapsed[c]) continue;
            if (prev_sp) ++span_gaps;
            prev_sp = true;
            cur_span_min += col_widths[c];
            span_fr += track_fr(model.cols[c]);
            if (track_fr(model.cols[c]) <= 0.0F && model.cols[c].min_len.unit == GRAVITY_LEN_AUTO) {
                ++auto_cnt_sp;
            }
        }
        cur_span_min += model.col_gap * static_cast<float>(span_gaps);
        const float deficit = std::max(0.0F, gi.intr.min_content_width - cur_span_min);
        if (deficit > kEps) {
            if (span_fr > kEps) {
                for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                    const float fw = track_fr(model.cols[c]);
                    if (!col_collapsed[c] && fw > 0.0F) {
                        col_widths[c] += deficit * (fw / span_fr);
                    }
                }
            } else if (auto_cnt_sp > 0U) {
                const float add_a = deficit / static_cast<float>(auto_cnt_sp);
                for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                    if (!col_collapsed[c] && track_fr(model.cols[c]) <= 0.0F &&
                        model.cols[c].min_len.unit == GRAVITY_LEN_AUTO) {
                        col_widths[c] += add_a;
                        fixed_cols_w += add_a;
                    }
                }
            }
        }
    }
    /* Expand non-fr tracks up to their max limits (e.g. auto / minmax(_, max)) if free space available */
    float avail_expand = std::max(0.0F, content_width - fixed_cols_w);
    if (total_fr_col <= kEps && avail_expand > kEps) {
        for (size_t c = 0U; c < num_cols && avail_expand > kEps; ++c) {
            if (!col_collapsed[c] && col_max[c] > col_widths[c]) {
                const float add = std::min(avail_expand, col_max[c] - col_widths[c]);
                col_widths[c] += add;
                fixed_cols_w += add;
                avail_expand -= add;
            }
        }
        /* Stretch auto columns if justify-content is stretch */
        if (cbox.style.justify_content == GRAVITY_ALIGN_STRETCH ||
            cbox.style.justify_content == GRAVITY_ALIGN_FLEX_START) {
            size_t auto_cnt = 0U;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!col_collapsed[c] &&
                    model.cols[c].min_len.unit == GRAVITY_LEN_AUTO && !model.cols[c].is_minmax) {
                    ++auto_cnt;
                }
            }
            if (auto_cnt > 0U && avail_expand > kEps) {
                const float add = avail_expand / static_cast<float>(auto_cnt);
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (!col_collapsed[c] &&
                        model.cols[c].min_len.unit == GRAVITY_LEN_AUTO && !model.cols[c].is_minmax) {
                        col_widths[c] += add;
                        fixed_cols_w += add;
                    }
                }
            }
        }
    }
    const float free_col_px = std::max(0.0F, content_width - fixed_cols_w);
    const float fr_divisor_col = std::max(1.0F, total_fr_col);
    const float px_per_fr_col = total_fr_col > kEps ? (free_col_px / fr_divisor_col) : 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
        const float fw = track_fr(model.cols[c]);
        if (fw > 0.0F) {
            col_widths[c] = std::max(col_widths[c], fw * px_per_fr_col);
        }
    }

    float total_cols_used = model.col_gap * static_cast<float>(active_col_gaps);
    for (const float cw : col_widths) total_cols_used += cw;
    float col_x_start = 0.0F;
    float col_x_step = model.col_gap;
    if (content_width > total_cols_used && active_col_cnt > 0U) {
        compute_just_offsets(cbox.style.justify_content, content_width - total_cols_used,
                             active_col_cnt, model.col_gap, col_x_start, col_x_step);
    }

    const bool grid_rtl = (cbox.style.direction == GRAVITY_DIRECTION_RTL);
    std::vector<float> col_x(num_cols, cbox.content_box.x + col_x_start);
    {
        if (grid_rtl) {
            float cx_cur = cbox.content_box.x + content_width - col_x_start;
            bool prev_act = false;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) {
                    col_x[c] = cx_cur;
                } else {
                    if (prev_act) cx_cur -= col_x_step;
                    cx_cur -= col_widths[c];
                    col_x[c] = cx_cur;
                    prev_act = true;
                }
            }
        } else {
            float cx_cur = cbox.content_box.x + col_x_start;
            bool prev_act = false;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) {
                    col_x[c] = cx_cur;
                } else {
                    if (prev_act) cx_cur += col_x_step;
                    col_x[c] = cx_cur;
                    cx_cur += col_widths[c];
                    prev_act = true;
                }
            }
        }
    }

    /* Layout each placed item and accumulate row heights */
    std::vector<float> row_heights(num_rows, 0.0F);
    for (size_t r = 0U; r < num_rows; ++r) {
        if (track_fr(model.rows[r]) <= 0.0F) {
            row_heights[r] = eval_track_min_px(model.rows[r], content_height, 0.0F, 0.0F);
        }
    }

    auto span_col_bounds = [&](size_t c_start, size_t c_span, float& out_x, float& out_w) noexcept {
        if (num_cols == 0U || c_start >= num_cols || c_span == 0U) {
            out_x = cbox.content_box.x;
            out_w = 0.0F;
            return;
        }
        const size_t c_end = std::min(num_cols - 1U, c_start + c_span - 1U);
        const float left = std::min(col_x[c_start], col_x[c_end]);
        const float right = std::max(col_x[c_start] + col_widths[c_start],
                                     col_x[c_end] + col_widths[c_end]);
        out_x = left;
        out_w = std::max(0.0F, right - left);
    };
    auto span_width_cols = [&](size_t c_start, size_t c_span) noexcept -> float {
        float sx = 0.0F, sw = 0.0F;
        span_col_bounds(c_start, c_span, sx, sw);
        return sw;
    };

    auto row_track_is_definite = [&](size_t r) noexcept -> bool {
        if (r >= num_rows) return false;
        const GridTrackSpec& tr = model.rows[r];
        if (tr.is_minmax) return false;
        return tr.min_len.unit == GRAVITY_LEN_PX ||
               (has_definite_height &&
                (tr.min_len.unit == GRAVITY_LEN_PERCENT || tr.min_len.unit == GRAVITY_LEN_CALC));
    };

    const GravityCssAlign default_just_items =
        cex != nullptr ? cex->justify_items : GRAVITY_ALIGN_STRETCH;
    const uint8_t default_just_flags =
        cex != nullptr ? cex->justify_items_flags : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL);
    const uint8_t default_align_flags =
        cex != nullptr ? cex->align_items_flags : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL);
    auto resolve_grid_item_align = [](GravityCssAlign raw_align,
                                      uint8_t flags,
                                      bool is_replaced,
                                      bool has_auto_margin) noexcept -> GravityCssAlign {
        if (has_auto_margin && raw_align == GRAVITY_ALIGN_STRETCH) {
            return GRAVITY_ALIGN_FLEX_START;
        }
        if (is_replaced && (flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U) {
            return GRAVITY_ALIGN_FLEX_START;
        }
        return raw_align;
    };
    auto apply_replaced_grid_stretch_width = [&](GravityBoxId item_id,
                                                 float cell_w,
                                                 GravityCssAlign j_align) {
        BoxRecord& rb = tree->boxes[item_id];
        if (!rb.has_intrinsic_hint || j_align != GRAVITY_ALIGN_STRETCH) return;
        if (rb.style.width.unit != GRAVITY_LEN_AUTO && rb.style.width.unit != GRAVITY_LEN_NONE) return;
        const float h_chrome = rb.padding.left + rb.padding.right + rb.border.left + rb.border.right +
                               rb.margin.left + rb.margin.right;
        const float target_cw = std::max(0.0F, cell_w - h_chrome);
        rb.content_box.width = clamp_dimension_box(tree, item_id, true, target_cw, rb.style.min_width,
                                                   rb.style.max_width, cell_w, nullptr);
        update_border_box_from_content(rb);
    };
    std::vector<float> item_pass1_avail_h(model.placed.size(), 0.0F);
    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        const float cell_w = span_width_cols(gi.col, gi.col_span);
        bool rows_def = (gi.row_span > 0U);
        float def_cell_h = model.row_gap * static_cast<float>(gi.row_span > 1U ? gi.row_span - 1U : 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
            if (!row_track_is_definite(r)) {
                rows_def = false;
                break;
            }
            def_cell_h += row_heights[r];
        }
        const float pass1_h = rows_def ? def_cell_h : 0.0F;
        item_pass1_avail_h[gi_idx] = pass1_h;

        BoxRecord& ib = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GravityCssAlign raw_j =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self : default_just_items;
        const uint8_t j_flags =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self_flags : default_just_flags;
        const bool has_h_auto_m = (ib.style.margin.left.unit == GRAVITY_LEN_AUTO ||
                                   ib.style.margin.right.unit == GRAVITY_LEN_AUTO);
        const GravityCssAlign j_align =
            resolve_grid_item_align(raw_j, j_flags, ib.has_intrinsic_hint, has_h_auto_m);
        const bool item_auto_w =
            (ib.style.width.unit == GRAVITY_LEN_AUTO || ib.style.width.unit == GRAVITY_LEN_NONE);
        const bool shrink_item_w = (j_align != GRAVITY_ALIGN_STRETCH && item_auto_w);

        ib.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        FloatTracker fl_tmp;
        layout_box_node(tree, styles, gi.box, cell_w, pass1_h, !shrink_item_w, opts, depth + 1U,
                        &fl_tmp, 0.0F, nullptr);
        apply_replaced_grid_stretch_width(gi.box, cell_w, j_align);
        const float need_h = ib.border_box.height + ib.margin.top + ib.margin.bottom;
        if (gi.row_span == 1U) {
            if (!row_track_is_definite(gi.row)) {
                row_heights[gi.row] = std::max(row_heights[gi.row], need_h);
            }
        } else {
            float spanned_h = model.row_gap * static_cast<float>(gi.row_span - 1U);
            size_t grow_r = SIZE_MAX;
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                spanned_h += row_heights[r];
                if (!row_track_is_definite(r)) grow_r = r;
            }
            if (grow_r != SIZE_MAX && need_h > spanned_h) {
                row_heights[grow_r] += (need_h - spanned_h);
            }
        }
    }

    const bool indef_pct_row_gap =
        (!has_definite_height &&
         (cbox.style.row_gap.unit == GRAVITY_LEN_PERCENT || cbox.style.row_gap.unit == GRAVITY_LEN_CALC));
    float rows_only_h = 0.0F;
    for (const float rh : row_heights) rows_only_h += rh;
    if (indef_pct_row_gap) {
        model.row_gap = resolve_box_prop_px(tree, container, "row-gap", cbox.style.row_gap,
                                            rows_only_h, 0.0F);
    }

    /* Distribute fr rows cleanly when height definite */
    if (has_definite_height && num_rows > 0U) {
        float fixed_rows_h = model.row_gap * static_cast<float>(num_rows - 1U);
        float total_fr_row = 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) total_fr_row += fw;
            else fixed_rows_h += row_heights[r];
        }
        const float px_per_fr_row =
            total_fr_row > kEps ? (std::max(0.0F, content_height - fixed_rows_h) / std::max(1.0F, total_fr_row)) : 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) row_heights[r] = std::max(row_heights[r], fw * px_per_fr_row);
        }
    }

    float total_tracks_h =
        (indef_pct_row_gap ? 0.0F : (model.row_gap * static_cast<float>(num_rows > 0U ? num_rows - 1U : 0U)));
    for (const float rh : row_heights) total_tracks_h += rh;

    float extra_row_start = 0.0F;
    float extra_row_step = model.row_gap;
    if (has_definite_height && content_height > total_tracks_h && num_rows > 0U) {
        if (cbox.style.align_content == GRAVITY_ALIGN_STRETCH) {
            size_t stretch_row_cnt = 0U;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (track_fr(model.rows[r]) <= 0.0F && model.rows[r].max_len.unit == GRAVITY_LEN_AUTO) {
                    ++stretch_row_cnt;
                }
            }
            if (stretch_row_cnt > 0U) {
                const float add_r =
                    (content_height - total_tracks_h) / static_cast<float>(stretch_row_cnt);
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (track_fr(model.rows[r]) <= 0.0F &&
                        model.rows[r].max_len.unit == GRAVITY_LEN_AUTO) {
                        row_heights[r] += add_r;
                    }
                }
            }
        } else {
            compute_just_offsets(cbox.style.align_content, content_height - total_tracks_h, num_rows,
                                 model.row_gap, extra_row_start, extra_row_step);
        }
    }

    std::vector<float> row_y(num_rows, cbox.content_box.y + extra_row_start);
    for (size_t r = 1U; r < num_rows; ++r) {
        row_y[r] = row_y[r - 1U] + row_heights[r - 1U] + extra_row_step;
    }

    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        BoxRecord& b = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GravityCssAlign raw_j =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self : default_just_items;
        const uint8_t j_flags =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self_flags : default_just_flags;
        const bool has_h_auto_m = (b.style.margin.left.unit == GRAVITY_LEN_AUTO ||
                                   b.style.margin.right.unit == GRAVITY_LEN_AUTO);
        const GravityCssAlign j_align =
            resolve_grid_item_align(raw_j, j_flags, b.has_intrinsic_hint, has_h_auto_m);

        const GravityCssAlign raw_a =
            b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
        const uint8_t a_flags =
            b.style.has_align_self ? (iex != nullptr ? iex->align_self_flags : 0U) : default_align_flags;
        const bool has_v_auto_m = (b.style.margin.top.unit == GRAVITY_LEN_AUTO ||
                                   b.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
        const GravityCssAlign a_align =
            resolve_grid_item_align(raw_a, a_flags, b.has_intrinsic_hint, has_v_auto_m);

        const float cell_w = span_width_cols(gi.col, gi.col_span);
        float cell_h = extra_row_step * static_cast<float>(gi.row_span > 0U ? gi.row_span - 1U : 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) cell_h += row_heights[r];

        const bool pct_h_dep =
            (b.style.height.unit == GRAVITY_LEN_PERCENT || b.style.height.unit == GRAVITY_LEN_CALC ||
             b.style.min_height.unit == GRAVITY_LEN_PERCENT ||
             b.style.max_height.unit == GRAVITY_LEN_PERCENT);
        if (pct_h_dep && std::fabs(cell_h - item_pass1_avail_h[gi_idx]) > kEps && cell_h > 0.0F) {
            const bool item_auto_w =
                (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
            const bool shrink_item_w = (j_align != GRAVITY_ALIGN_STRETCH && item_auto_w);
            b.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
            FloatTracker fl_tmp;
            layout_box_node(tree, styles, gi.box, cell_w, cell_h, !shrink_item_w, opts, depth + 1U,
                            &fl_tmp, 0.0F, nullptr);
            apply_replaced_grid_stretch_width(gi.box, cell_w, j_align);
        }

        if (a_align == GRAVITY_ALIGN_STRETCH &&
            (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE)) {
            const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                                   b.margin.top + b.margin.bottom;
            const float stretch_h = clamp_dimension_box(tree, gi.box, false, std::max(0.0F, cell_h - v_chrome),
                                                        b.style.min_height, b.style.max_height, cell_h, nullptr);
            if (b.has_intrinsic_hint) {
                b.content_box.height = stretch_h;
            } else {
                b.content_box.height = std::max(b.content_box.height, stretch_h);
            }
            update_border_box_from_content(b);
        }

        const float item_w = b.border_box.width + b.margin.left + b.margin.right;
        const float item_h = b.border_box.height + b.margin.top + b.margin.bottom;
        float dx_cell = 0.0F;
        if (j_align == GRAVITY_ALIGN_CENTER) dx_cell = std::max(0.0F, cell_w - item_w) * kHalf;
        else if (j_align == GRAVITY_ALIGN_FLEX_END) dx_cell = std::max(0.0F, cell_w - item_w);

        float dy_cell = 0.0F;
        if (a_align == GRAVITY_ALIGN_CENTER) dy_cell = std::max(0.0F, cell_h - item_h) * kHalf;
        else if (a_align == GRAVITY_ALIGN_FLEX_END) dy_cell = std::max(0.0F, cell_h - item_h);

        float placed_x = col_x[gi.col];
        float placed_w = 0.0F;
        span_col_bounds(gi.col, gi.col_span, placed_x, placed_w);
        const float dst_x = placed_x + dx_cell + b.margin.left;
        const float dst_y = row_y[gi.row] + dy_cell + b.margin.top;
        shift_box_subtree(tree, gi.box, dst_x - b.border_box.x, dst_y - b.border_box.y);
    }

    out_used_height =
        indef_pct_row_gap
            ? total_tracks_h
            : (row_y.empty() ? 0.0F : (row_y.back() + row_heights.back() - cbox.content_box.y));

    /* Direct abspos children of the grid container (CSS Grid §10.1 & §10.2) */
    const bool grid_is_oof_cb =
        (cbox.style.position != GRAVITY_POSITION_STATIC || cbox.style.transform.has_transform);
    const GravityEdgeSizes cpad = resolve_edges_px(cbox.style.padding, content_width);
    const float grid_content_h = has_definite_height ? content_height : out_used_height;
    const float pad_box_x = cbox.content_box.x - cpad.left;
    const float pad_box_y = cbox.content_box.y - cpad.top;
    const float pad_box_w = content_width + cpad.left + cpad.right;
    const float pad_box_h = grid_content_h + cpad.top + cpad.bottom;
    for (const GravityBoxId och : model.oof_children) {
        BoxRecord& ob = tree->boxes[och];
        if (ob.style.position == GRAVITY_POSITION_FIXED) continue;
        if (!grid_is_oof_cb) {
            const GravityRect content_r{cbox.content_box.x, cbox.content_box.y, content_width,
                                        grid_content_h};
            ob.oof_align_rect = content_r;
            ob.has_oof_align_rect = true;
            ob.static_pos_x = content_r.x;
            ob.static_pos_y = content_r.y;
            ob.has_static_pos = true;
            continue;
        }
        const bool has_c = (ob.style.grid_col_start != 0 || ob.style.grid_col_end != 0);
        const bool has_r = (ob.style.grid_row_start != 0 || ob.style.grid_row_end != 0);

        auto resolve_oof_grid_line = [](int32_t raw, size_t track_count, size_t& out_idx) noexcept -> bool {
            if (raw > 0) {
                const size_t idx = static_cast<size_t>(raw - 1);
                if (idx > track_count) return false;
                out_idx = idx;
                return true;
            }
            if (raw < 0) {
                const int32_t pos = static_cast<int32_t>(track_count + 1U) + raw;
                if (pos < 0 || static_cast<size_t>(pos) > track_count) return false;
                out_idx = static_cast<size_t>(pos);
                return true;
            }
            return false;
        };
        float area_x = has_c ? pad_box_x : cbox.content_box.x;
        float area_w = has_c ? pad_box_w : content_width;
        if (has_c && num_cols > 0U) {
            size_t s = 0U;
            size_t e = num_cols;
            const bool valid_s = (ob.style.grid_col_start != 0) &&
                                 resolve_oof_grid_line(ob.style.grid_col_start, num_cols, s);
            const bool valid_e = (ob.style.grid_col_end != 0) &&
                                 resolve_oof_grid_line(ob.style.grid_col_end, num_cols, e);
            if (!valid_s && !valid_e) {
                area_x = pad_box_x;
                area_w = pad_box_w;
            } else if (valid_s && valid_e && e > s) {
                span_col_bounds(std::min(s, num_cols - 1U), e - s, area_x, area_w);
            } else if (valid_s && !valid_e) {
                const size_t c0 = std::min(s, num_cols - 1U);
                if (s == num_cols) {
                    area_x = grid_rtl ? pad_box_x : (pad_box_x + pad_box_w);
                    area_w = 0.0F;
                } else if (grid_rtl) {
                    const float line_right = col_x[c0] + col_widths[c0];
                    area_x = pad_box_x;
                    area_w = line_right - pad_box_x;
                } else {
                    area_x = col_x[c0];
                    area_w = (pad_box_x + pad_box_w) - col_x[c0];
                }
            } else if (!valid_s && valid_e) {
                const size_t c_end = std::min(e, num_cols);
                if (grid_rtl) {
                    const float line_right =
                        (c_end < num_cols) ? (col_x[c_end] + col_widths[c_end]) : cbox.content_box.x;
                    area_x = line_right;
                    area_w = (pad_box_x + pad_box_w) - line_right;
                } else {
                    const float line_left =
                        (c_end < num_cols) ? col_x[c_end] : (cbox.content_box.x + content_width);
                    area_x = pad_box_x;
                    area_w = line_left - pad_box_x;
                }
            } else {
                span_col_bounds(std::min(s, num_cols - 1U), 1U, area_x, area_w);
            }
        }
        float area_y = has_r ? pad_box_y : cbox.content_box.y;
        float area_h = has_r ? pad_box_h : grid_content_h;
        if (has_r && num_rows > 0U) {
            size_t s = 0U;
            size_t e = num_rows;
            const bool valid_s = (ob.style.grid_row_start != 0) &&
                                 resolve_oof_grid_line(ob.style.grid_row_start, num_rows, s);
            const bool valid_e = (ob.style.grid_row_end != 0) &&
                                 resolve_oof_grid_line(ob.style.grid_row_end, num_rows, e);
            if (!valid_s && !valid_e) {
                area_y = pad_box_y;
                area_h = pad_box_h;
            } else if (valid_s && valid_e && e > s) {
                const size_t r0 = std::min(s, num_rows - 1U);
                const size_t r1 = std::min(num_rows, e);
                area_y = row_y[r0];
                area_h = extra_row_step * static_cast<float>(r1 - r0 > 0U ? (r1 - r0 - 1U) : 0U);
                for (size_t r = r0; r < r1; ++r) area_h += row_heights[r];
            } else if (valid_s && !valid_e) {
                const size_t r0 = std::min(s, num_rows - 1U);
                if (s == num_rows) {
                    area_y = pad_box_y + pad_box_h;
                    area_h = 0.0F;
                } else {
                    area_y = row_y[r0];
                    area_h = (pad_box_y + pad_box_h) - row_y[r0];
                }
            } else if (!valid_s && valid_e) {
                const size_t r_end = std::min(e, num_rows);
                const float line_top =
                    (r_end < num_rows) ? row_y[r_end] : (pad_box_y + pad_box_h);
                area_y = pad_box_y;
                area_h = line_top - pad_box_y;
            } else {
                const size_t r0 = std::min(s, num_rows - 1U);
                area_y = row_y[r0];
                area_h = row_heights[r0];
            }
        }
        const GravityRect area_r{area_x, area_y, area_w, area_h};
        if (grid_is_oof_cb) {
            ob.oof_cb_rect = GravityRect{area_x, area_y, std::max(0.0F, area_w), std::max(0.0F, area_h)};
            ob.has_oof_cb_override = true;
        }
        ob.oof_align_rect = area_r;
        ob.has_oof_align_rect = true;
        ob.static_pos_x = area_x;
        ob.static_pos_y = area_y;
        ob.has_static_pos = true;
    }
}

} /* namespace gravity::layout_internal */
