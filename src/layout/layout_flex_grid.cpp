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
    float grow = 0.0F;
    float shrink = 1.0F;
    float outer_main_chrome = 0.0F;
    float outer_cross_chrome = 0.0F;
    bool margin_main_start_auto = false;
    bool margin_main_end_auto = false;
    bool margin_cross_start_auto = false;
    bool margin_cross_end_auto = false;
    bool frozen = false;
};

struct FlexLine {
    size_t start_idx = 0U;
    size_t count = 0U;
    float cross_size = 0.0F;
};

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
                tree->deferred_oof_boxes.push_back(ch);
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
                intr_mn = std::max(intr_mn, gi.intr.min_content_width);
                intr_mx = std::max(intr_mx, gi.intr.max_content_width);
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
    const float main_gap =
        resolve_box_prop_px(tree, container, is_row ? "column-gap" : "row-gap",
                            is_row ? cbox.style.column_gap : cbox.style.row_gap,
                            is_row ? content_width : content_height, 0.0F);
    const float cross_gap =
        resolve_box_prop_px(tree, container, is_row ? "row-gap" : "column-gap",
                            is_row ? cbox.style.row_gap : cbox.style.column_gap,
                            is_row ? content_height : content_width, 0.0F);
    const float avail_main = is_row ? content_width : (has_definite_height ? content_height : 0.0F);

    std::vector<GravityBoxId> children;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& br = tree->boxes[ch];
        if (is_out_of_flow(br)) {
            tree->boxes[ch].static_pos_x = cbox.content_box.x;
            tree->boxes[ch].static_pos_y = cbox.content_box.y;
            tree->boxes[ch].has_static_pos = true;
            tree->deferred_oof_boxes.push_back(ch);
            continue;
        }
        children.push_back(ch);
    }
    std::stable_sort(children.begin(), children.end(), [&](GravityBoxId a, GravityBoxId b) {
        return tree->boxes[a].style.order < tree->boxes[b].style.order;
    });

    if (children.empty()) {
        out_used_height = 0.0F;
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
        it.outer_main_chrome =
            is_row ? (b.padding.left + b.padding.right + b.border.left + b.border.right +
                      b.margin.left + b.margin.right)
                   : (b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                      b.margin.top + b.margin.bottom);
        it.outer_cross_chrome =
            is_row ? (b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                      b.margin.top + b.margin.bottom)
                   : (b.padding.left + b.padding.right + b.border.left + b.border.right +
                      b.margin.left + b.margin.right);

        const GravityCssLength basis_len =
            (b.style.flex_basis.unit != GRAVITY_LEN_AUTO && b.style.flex_basis.unit != GRAVITY_LEN_NONE)
                ? b.style.flex_basis
                : (is_row ? b.style.width : b.style.height);

        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, ch, opts);
        const bool basis_is_pct_indef =
            !has_definite_main &&
            (basis_len.unit == GRAVITY_LEN_PERCENT || basis_len.unit == GRAVITY_LEN_CALC);
        if (!basis_is_pct_indef &&
            basis_len.unit != GRAVITY_LEN_AUTO && basis_len.unit != GRAVITY_LEN_NONE) {
            it.base_main = resolve_length_px(basis_len, avail_main, 0.0F);
        } else {
            FloatTracker fl_tmp;
            layout_box_node(tree, styles, ch, is_row ? content_width : content_width,
                            content_height, !is_row, opts, depth + 1U, &fl_tmp, 0.0F, nullptr);
            it.base_main = is_row ? intr.max_content_width : tree->boxes[ch].content_box.height;
        }

        const GravityCssLength min_l = is_row ? b.style.min_width : b.style.min_height;
        const GravityCssLength max_l = is_row ? b.style.max_width : b.style.max_height;
        const bool has_explicit_min =
            ex != nullptr ? (is_row ? ex->has_explicit_min_width : ex->has_explicit_min_height) : false;
        if (has_explicit_min && min_l.unit != GRAVITY_LEN_AUTO && min_l.unit != GRAVITY_LEN_NONE) {
            it.min_main = resolve_length_px(min_l, avail_main, 0.0F);
        } else if (!has_explicit_min && b.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE && is_row) {
            it.min_main = std::min(intr.min_content_width, it.base_main);
        } else {
            it.min_main = 0.0F;
        }
        if (max_l.unit == GRAVITY_LEN_PX || max_l.unit == GRAVITY_LEN_PERCENT ||
            max_l.unit == GRAVITY_LEN_CALC) {
            it.max_main = resolve_length_px(max_l, avail_main, kInfinitySize);
        }
        items.push_back(it);
    }

    /* Break items into flex lines when flex-wrap is wrap / wrap-reverse */
    std::vector<FlexLine> lines;
    if (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP || !has_definite_main || avail_main <= 0.0F) {
        lines.push_back(FlexLine{0U, items.size(), 0.0F});
    } else {
        size_t start = 0U;
        float used = 0.0F;
        for (size_t i = 0U; i < items.size(); ++i) {
            const float need = items[i].base_main + items[i].outer_main_chrome +
                               ((i > start) ? main_gap : 0.0F);
            if (i > start && used + need > avail_main + kEps) {
                lines.push_back(FlexLine{start, i - start, 0.0F});
                start = i;
                used = items[i].base_main + items[i].outer_main_chrome;
            } else {
                used += need;
            }
        }
        if (start < items.size()) {
            lines.push_back(FlexLine{start, items.size() - start, 0.0F});
        }
    }

    float total_cross = 0.0F;
    for (size_t li = 0U; li < lines.size(); ++li) {
        FlexLine& ln = lines[li];
        const float line_avail_main =
            std::max(0.0F, avail_main - main_gap * static_cast<float>(ln.count > 0U ? ln.count - 1U : 0U));
        resolve_flex_line_lengths(items, ln.start_idx, ln.count, line_avail_main, has_definite_main);

        for (size_t i = 0U; i < ln.count; ++i) {
            FlexItem& it = items[ln.start_idx + i];
            tree->boxes[it.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
            const GravityCssLength saved_w = tree->boxes[it.box].style.width;
            const GravityCssLength saved_h = tree->boxes[it.box].style.height;
            if (is_row) {
                tree->boxes[it.box].style.width = GravityCssLength{GRAVITY_LEN_PX, it.target_main, 0.0F};
            } else if (has_definite_main || saved_h.unit == GRAVITY_LEN_PX) {
                tree->boxes[it.box].style.height = GravityCssLength{GRAVITY_LEN_PX, it.target_main, 0.0F};
            }
            FloatTracker fl_tmp;
            layout_box_node(tree, styles, it.box, is_row ? it.target_main : content_width,
                            is_row ? content_height : it.target_main, true, opts, depth + 1U,
                            &fl_tmp, 0.0F, nullptr);
            tree->boxes[it.box].style.width = saved_w;
            tree->boxes[it.box].style.height = saved_h;

            if (!is_row && !has_definite_main) {
                it.target_main = tree->boxes[it.box].content_box.height;
            }
            it.cross_size = is_row
                                ? (tree->boxes[it.box].border_box.height + tree->boxes[it.box].margin.top +
                                   tree->boxes[it.box].margin.bottom)
                                : (tree->boxes[it.box].border_box.width + tree->boxes[it.box].margin.left +
                                   tree->boxes[it.box].margin.right);
            ln.cross_size = std::max(ln.cross_size, it.cross_size);
        }
        total_cross += ln.cross_size;
        if (li > 0U) total_cross += cross_gap;
    }

    const float container_cross = is_row ? (has_definite_height ? content_height : total_cross) : content_width;
    float cross_start_off = 0.0F;
    float cross_step_gap = cross_gap;
    if (lines.size() == 1U && container_cross > lines[0].cross_size) {
        lines[0].cross_size = container_cross;
        total_cross = container_cross;
    } else if (lines.size() > 1U && container_cross > total_cross) {
        if (cbox.style.align_content == GRAVITY_ALIGN_STRETCH) {
            const float add_each = (container_cross - total_cross) / static_cast<float>(lines.size());
            for (FlexLine& ln : lines) ln.cross_size += add_each;
            total_cross = container_cross;
        } else {
            compute_just_offsets(cbox.style.align_content, container_cross - total_cross, lines.size(),
                                 cross_gap, cross_start_off, cross_step_gap);
        }
    }

    const bool wrap_reverse = (cbox.style.flex_wrap == GRAVITY_FLEX_WRAP_REVERSE);
    float cur_cross = (is_row ? cbox.content_box.y : cbox.content_box.x) + cross_start_off;
    for (size_t li = 0U; li < lines.size(); ++li) {
        const FlexLine& ln = wrap_reverse ? lines[lines.size() - 1U - li] : lines[li];
        float used_main = main_gap * static_cast<float>(ln.count > 0U ? ln.count - 1U : 0U);
        size_t auto_main_margins = 0U;
        for (size_t i = 0U; i < ln.count; ++i) {
            const FlexItem& it = items[ln.start_idx + i];
            used_main += it.target_main + it.outer_main_chrome;
            if (it.margin_main_start_auto) ++auto_main_margins;
            if (it.margin_main_end_auto) ++auto_main_margins;
        }

        const float free_main = has_definite_main ? std::max(0.0F, avail_main - used_main) : 0.0F;
        const float auto_m_share =
            auto_main_margins > 0U ? (free_main / static_cast<float>(auto_main_margins)) : 0.0F;

        float main_off = 0.0F;
        float step_gap = main_gap;
        if (auto_main_margins == 0U) {
            compute_just_offsets(cbox.style.justify_content, free_main, ln.count,
                                 main_gap, main_off, step_gap);
        }

        float cur_main = (is_row ? cbox.content_box.x : cbox.content_box.y) + main_off;
        for (size_t k = 0U; k < ln.count; ++k) {
            const size_t idx = is_reverse ? (ln.start_idx + ln.count - 1U - k) : (ln.start_idx + k);
            const FlexItem& it = items[idx];
            BoxRecord& b = tree->boxes[it.box];
            if (it.margin_main_start_auto) {
                if (is_row) b.margin.left = auto_m_share;
                else b.margin.top = auto_m_share;
            }
            if (it.margin_main_end_auto) {
                if (is_row) b.margin.right = auto_m_share;
                else b.margin.bottom = auto_m_share;
            }

            const GravityCssAlign align =
                b.style.has_align_self ? b.style.align_self : cbox.style.align_items;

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
                if (align == GRAVITY_ALIGN_FLEX_END) cross_off = free_cross;
                else if (align == GRAVITY_ALIGN_CENTER) cross_off = free_cross * kHalf;
            }

            const float dst_bx =
                (is_row ? cur_main : (cur_cross + cross_off)) + b.margin.left;
            const float dst_by =
                (is_row ? (cur_cross + cross_off) : cur_main) + b.margin.top;
            shift_box_subtree(tree, it.box, dst_bx - b.border_box.x, dst_by - b.border_box.y);

            const float extra_m = (it.margin_main_start_auto ? auto_m_share : 0.0F) +
                                  (it.margin_main_end_auto ? auto_m_share : 0.0F);
            cur_main += it.target_main + it.outer_main_chrome + extra_m + step_gap;
        }
        cur_cross += ln.cross_size + cross_step_gap;
    }

    if (is_row) {
        out_used_height = total_cross;
    } else {
        float used_main_total = main_gap * static_cast<float>(items.size() > 0U ? items.size() - 1U : 0U);
        for (const FlexItem& it : items) used_main_total += it.target_main + it.outer_main_chrome;
        out_used_height = used_main_total;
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
    if (model.placed.empty()) {
        out_used_height = 0.0F;
        return;
    }

    /* Resolve column track sizes (§12.5 base, max growth, fr) */
    std::vector<float> col_widths(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    std::vector<bool> col_has_item(num_cols, false);
    for (const GridPlacedItem& gi : model.placed) {
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) col_has_item[c] = true;
    }

    float fixed_cols_w = model.col_gap * static_cast<float>(num_cols > 0U ? num_cols - 1U : 0U);
    float total_fr_col = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (model.col_auto_fit && !col_has_item[c]) continue;
        float intr_mn = 0.0F, intr_mx = 0.0F;
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.col == c && gi.col_span == 1U) {
                intr_mn = std::max(intr_mn, gi.intr.min_content_width);
                intr_mx = std::max(intr_mx, gi.intr.max_content_width);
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
    /* Expand non-fr tracks up to their max limits (e.g. auto / minmax(_, max)) if free space available */
    float avail_expand = std::max(0.0F, content_width - fixed_cols_w);
    if (total_fr_col <= kEps && avail_expand > kEps) {
        for (size_t c = 0U; c < num_cols && avail_expand > kEps; ++c) {
            if (col_max[c] > col_widths[c]) {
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
                if (model.cols[c].min_len.unit == GRAVITY_LEN_AUTO && !model.cols[c].is_minmax &&
                    (!model.col_auto_fit || col_has_item[c])) {
                    ++auto_cnt;
                }
            }
            if (auto_cnt > 0U && avail_expand > kEps) {
                const float add = avail_expand / static_cast<float>(auto_cnt);
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (model.cols[c].min_len.unit == GRAVITY_LEN_AUTO && !model.cols[c].is_minmax &&
                        (!model.col_auto_fit || col_has_item[c])) {
                        col_widths[c] += add;
                        fixed_cols_w += add;
                    }
                }
            }
        }
    }
    const float free_col_px = std::max(0.0F, content_width - fixed_cols_w);
    const float px_per_fr_col = total_fr_col > kEps ? (free_col_px / total_fr_col) : 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (model.col_auto_fit && !col_has_item[c]) continue;
        const float fw = track_fr(model.cols[c]);
        if (fw > 0.0F) {
            col_widths[c] = std::max(col_widths[c], fw * px_per_fr_col);
        }
    }

    float total_cols_used = model.col_gap * static_cast<float>(num_cols > 0U ? num_cols - 1U : 0U);
    for (const float cw : col_widths) total_cols_used += cw;
    float col_x_start = 0.0F;
    float col_x_step = model.col_gap;
    if (content_width > total_cols_used && num_cols > 0U) {
        compute_just_offsets(cbox.style.justify_content, content_width - total_cols_used, num_cols,
                             model.col_gap, col_x_start, col_x_step);
    }

    /* Layout each placed item and accumulate row heights */
    std::vector<float> row_heights(num_rows, 0.0F);
    for (size_t r = 0U; r < num_rows; ++r) {
        if (track_fr(model.rows[r]) <= 0.0F) {
            row_heights[r] = eval_track_min_px(model.rows[r], content_height, 0.0F, 0.0F);
        }
    }

    const GravityCssAlign default_just_items =
        cex != nullptr ? cex->justify_items : GRAVITY_ALIGN_STRETCH;
    for (const GridPlacedItem& gi : model.placed) {
        float cell_w = col_x_step * static_cast<float>(gi.col_span > 0U ? gi.col_span - 1U : 0U);
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) cell_w += col_widths[c];

        BoxRecord& ib = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GravityCssAlign j_align =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self : default_just_items;
        const bool item_auto_w =
            (ib.style.width.unit == GRAVITY_LEN_AUTO || ib.style.width.unit == GRAVITY_LEN_NONE);
        const bool shrink_item_w = (j_align != GRAVITY_ALIGN_STRETCH && item_auto_w);

        ib.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        FloatTracker fl_tmp;
        layout_box_node(tree, styles, gi.box, cell_w, content_height, !shrink_item_w, opts, depth + 1U,
                        &fl_tmp, 0.0F, nullptr);
        const float need_h = ib.border_box.height + ib.margin.top + ib.margin.bottom;
        if (gi.row_span == 1U) {
            row_heights[gi.row] = std::max(row_heights[gi.row], need_h);
        } else {
            float spanned_h = model.row_gap * static_cast<float>(gi.row_span - 1U);
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) spanned_h += row_heights[r];
            if (need_h > spanned_h) {
                row_heights[std::min(num_rows - 1U, gi.row + gi.row_span - 1U)] += (need_h - spanned_h);
            }
        }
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
            total_fr_row > kEps ? (std::max(0.0F, content_height - fixed_rows_h) / total_fr_row) : 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) row_heights[r] = std::max(row_heights[r], fw * px_per_fr_row);
        }
    }

    float total_tracks_h = model.row_gap * static_cast<float>(num_rows > 0U ? num_rows - 1U : 0U);
    for (const float rh : row_heights) total_tracks_h += rh;

    float extra_row_start = 0.0F;
    float extra_row_step = model.row_gap;
    if (has_definite_height && content_height > total_tracks_h && num_rows > 0U) {
        compute_just_offsets(cbox.style.align_content, content_height - total_tracks_h, num_rows,
                             model.row_gap, extra_row_start, extra_row_step);
    }

    std::vector<float> col_x(num_cols, cbox.content_box.x + col_x_start);
    for (size_t c = 1U; c < num_cols; ++c) col_x[c] = col_x[c - 1U] + col_widths[c - 1U] + col_x_step;
    std::vector<float> row_y(num_rows, cbox.content_box.y + extra_row_start);
    for (size_t r = 1U; r < num_rows; ++r) {
        row_y[r] = row_y[r - 1U] + row_heights[r - 1U] + extra_row_step;
    }

    for (const GridPlacedItem& gi : model.placed) {
        BoxRecord& b = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GravityCssAlign j_align =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self : default_just_items;
        const GravityCssAlign a_align =
            b.style.has_align_self ? b.style.align_self : cbox.style.align_items;

        float cell_w = col_x_step * static_cast<float>(gi.col_span > 0U ? gi.col_span - 1U : 0U);
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) cell_w += col_widths[c];
        float cell_h = extra_row_step * static_cast<float>(gi.row_span > 0U ? gi.row_span - 1U : 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) cell_h += row_heights[r];

        if (a_align == GRAVITY_ALIGN_STRETCH && b.style.height.unit == GRAVITY_LEN_AUTO) {
            const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                                   b.margin.top + b.margin.bottom;
            b.content_box.height = std::max(b.content_box.height, std::max(0.0F, cell_h - v_chrome));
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

        const float dst_x = col_x[gi.col] + dx_cell + b.margin.left;
        const float dst_y = row_y[gi.row] + dy_cell + b.margin.top;
        shift_box_subtree(tree, gi.box, dst_x - b.border_box.x, dst_y - b.border_box.y);
    }

    out_used_height = row_y.empty() ? 0.0F : (row_y.back() + row_heights.back() - cbox.content_box.y);
}

} /* namespace gravity::layout_internal */
