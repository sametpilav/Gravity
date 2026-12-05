#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kEps = 1e-4F;

struct FlexItem {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    float base_main = 0.0F;
    float target_main = 0.0F;
    float min_main = 0.0F;
    float max_main = 1e9F;
    float cross_size = 0.0F;
    float grow = 0.0F;
    float shrink = 1.0F;
    float outer_main_chrome = 0.0F;
    float outer_cross_chrome = 0.0F;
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
                               float avail_main) noexcept {
    float initial_used = 0.0F;
    for (size_t i = 0U; i < count; ++i) {
        FlexItem& it = items[start + i];
        it.target_main = std::clamp(it.base_main, it.min_main, it.max_main);
        it.frozen = false;
        initial_used += it.base_main + it.outer_main_chrome;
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
};

float track_base_px(const GravityCssGridTrack& tr, float avail_px, float intr_px) noexcept {
    const GravityCssLength len = tr.is_minmax ? tr.min_size : tr.min_size;
    if (len.unit == GRAVITY_LEN_PX || len.unit == GRAVITY_LEN_PERCENT || len.unit == GRAVITY_LEN_CALC) {
        return resolve_length_px(len, avail_px, 0.0F);
    }
    if (len.unit == GRAVITY_LEN_AUTO || len.unit == GRAVITY_LEN_MIN_CONTENT ||
        len.unit == GRAVITY_LEN_MAX_CONTENT) {
        return intr_px;
    }
    return 0.0F;
}

float track_fr_weight(const GravityCssGridTrack& tr) noexcept {
    const GravityCssLength& l = tr.is_minmax ? tr.max_size : tr.min_size;
    return l.unit == GRAVITY_LEN_FR ? std::max(0.0F, l.value) : 0.0F;
}

} /* namespace */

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
    const float main_gap =
        resolve_length_px(is_row ? cbox.style.column_gap : cbox.style.row_gap,
                          is_row ? content_width : content_height, 0.0F);
    const float cross_gap =
        resolve_length_px(is_row ? cbox.style.row_gap : cbox.style.column_gap,
                          is_row ? content_height : content_width, 0.0F);
    const float avail_main = is_row ? content_width : (has_definite_height ? content_height : 0.0F);

    std::vector<GravityBoxId> children;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& br = tree->boxes[ch];
        if (br.style.position == GRAVITY_POSITION_ABSOLUTE ||
            br.style.position == GRAVITY_POSITION_FIXED) {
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
        b.padding = resolve_edges_px(b.style.padding, content_width);
        b.border = resolve_edges_px(b.style.border_width, content_width);
        b.margin = resolve_edges_px(b.style.margin, content_width);

        FlexItem it;
        it.box = ch;
        it.grow = b.style.flex_grow;
        it.shrink = b.style.flex_shrink;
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
        if (basis_len.unit != GRAVITY_LEN_AUTO && basis_len.unit != GRAVITY_LEN_NONE) {
            it.base_main = resolve_length_px(basis_len, avail_main, 0.0F);
        } else {
            layout_box_node(tree, styles, ch, content_width, content_height, false, opts, depth + 1U);
            it.base_main = is_row ? intr.max_content_width : tree->boxes[ch].content_box.height;
        }
        const GravityCssLength min_l = is_row ? b.style.min_width : b.style.min_height;
        const GravityCssLength max_l = is_row ? b.style.max_width : b.style.max_height;
        if (min_l.unit == GRAVITY_LEN_PX || min_l.unit == GRAVITY_LEN_PERCENT ||
            min_l.unit == GRAVITY_LEN_CALC) {
            it.min_main = resolve_length_px(min_l, avail_main, 0.0F);
        } else {
            it.min_main = 0.0F;
        }
        if (max_l.unit == GRAVITY_LEN_PX || max_l.unit == GRAVITY_LEN_PERCENT ||
            max_l.unit == GRAVITY_LEN_CALC) {
            it.max_main = resolve_length_px(max_l, avail_main, 1e9F);
        }
        items.push_back(it);
    }

    /* Break items into flex lines when flex-wrap: wrap is active */
    std::vector<FlexLine> lines;
    if (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP || avail_main <= 0.0F) {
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
        resolve_flex_line_lengths(items, ln.start_idx, ln.count, line_avail_main);

        for (size_t i = 0U; i < ln.count; ++i) {
            FlexItem& it = items[ln.start_idx + i];
            tree->boxes[it.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
            const GravityCssLength saved_w = tree->boxes[it.box].style.width;
            const GravityCssLength saved_h = tree->boxes[it.box].style.height;
            if (is_row) {
                tree->boxes[it.box].style.width = GravityCssLength{GRAVITY_LEN_PX, it.target_main, 0.0F};
            } else {
                tree->boxes[it.box].style.height = GravityCssLength{GRAVITY_LEN_PX, it.target_main, 0.0F};
            }
            layout_box_node(tree, styles, it.box, is_row ? it.target_main : content_width,
                            is_row ? content_height : it.target_main, true, opts, depth + 1U);
            tree->boxes[it.box].style.width = saved_w;
            tree->boxes[it.box].style.height = saved_h;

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

    if (lines.size() == 1U && has_definite_height && is_row) {
        lines[0].cross_size = std::max(lines[0].cross_size, content_height);
        total_cross = lines[0].cross_size;
    }

    /* Position each item inside its flex line */
    float cur_cross = is_row ? cbox.content_box.y : cbox.content_box.x;
    for (const FlexLine& ln : lines) {
        float used_main = main_gap * static_cast<float>(ln.count > 0U ? ln.count - 1U : 0U);
        for (size_t i = 0U; i < ln.count; ++i) {
            const FlexItem& it = items[ln.start_idx + i];
            used_main += it.target_main + it.outer_main_chrome;
        }
        float main_off = 0.0F;
        float step_gap = main_gap;
        compute_just_offsets(cbox.style.justify_content, avail_main - used_main, ln.count,
                             main_gap, main_off, step_gap);

        float cur_main = (is_row ? cbox.content_box.x : cbox.content_box.y) + main_off;
        for (size_t k = 0U; k < ln.count; ++k) {
            const size_t idx = is_reverse ? (ln.start_idx + ln.count - 1U - k) : (ln.start_idx + k);
            const FlexItem& it = items[idx];
            BoxRecord& b = tree->boxes[it.box];
            const GravityCssAlign align =
                b.style.has_align_self ? b.style.align_self : cbox.style.align_items;

            if (align == GRAVITY_ALIGN_STRETCH &&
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
            if (align == GRAVITY_ALIGN_FLEX_END) cross_off = ln.cross_size - item_cross;
            else if (align == GRAVITY_ALIGN_CENTER) cross_off = (ln.cross_size - item_cross) * kHalf;

            const float dst_bx =
                (is_row ? cur_main : (cur_cross + cross_off)) + b.margin.left;
            const float dst_by =
                (is_row ? (cur_cross + cross_off) : cur_main) + b.margin.top;
            shift_box_subtree(tree, it.box, dst_bx - b.border_box.x, dst_by - b.border_box.y);

            cur_main += it.target_main + it.outer_main_chrome + step_gap;
        }
        cur_cross += ln.cross_size + cross_gap;
    }

    out_used_height = is_row ? total_cross : std::max(0.0F, cur_cross - cbox.content_box.x);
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
    const float col_gap = resolve_length_px(cbox.style.column_gap, content_width, 0.0F);
    const float row_gap = resolve_length_px(cbox.style.row_gap, content_height, 0.0F);

    size_t tmpl_col_count = 0U;
    const GravityCssGridTrack* tmpl_cols =
        gravity_css_grid_cols_for_node(styles, cbox.dom_node, &tmpl_col_count);
    size_t tmpl_row_count = 0U;
    const GravityCssGridTrack* tmpl_rows =
        gravity_css_grid_rows_for_node(styles, cbox.dom_node, &tmpl_row_count);

    const size_t num_cols = std::max<size_t>(1U, tmpl_col_count);

    std::vector<GravityBoxId> children;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& br = tree->boxes[ch];
        if (br.style.position == GRAVITY_POSITION_ABSOLUTE ||
            br.style.position == GRAVITY_POSITION_FIXED) {
            continue;
        }
        children.push_back(ch);
    }

    /* Auto-placement matrix */
    std::vector<std::vector<bool>> occupied;
    auto ensure_row = [&](size_t r) {
        if (r >= occupied.size()) {
            occupied.resize(r + 1U, std::vector<bool>(num_cols, false));
        }
    };
    auto can_place = [&](size_t r, size_t c, size_t rs, size_t cs) -> bool {
        if (c + cs > num_cols) return false;
        ensure_row(r + rs - 1U);
        for (size_t rr = r; rr < r + rs; ++rr) {
            for (size_t cc = c; cc < c + cs; ++cc) {
                if (occupied[rr][cc]) return false;
            }
        }
        return true;
    };
    auto mark_placed = [&](size_t r, size_t c, size_t rs, size_t cs) {
        ensure_row(r + rs - 1U);
        for (size_t rr = r; rr < r + rs; ++rr) {
            for (size_t cc = c; cc < c + cs; ++cc) occupied[rr][cc] = true;
        }
    };

    std::vector<GridPlacedItem> placed;
    size_t cursor_r = 0U;
    size_t cursor_c = 0U;
    size_t max_rows = std::max<size_t>(1U, tmpl_row_count);

    for (const GravityBoxId ch : children) {
        const BoxRecord& b = tree->boxes[ch];
        GridPlacedItem gi;
        gi.box = ch;
        if (b.style.grid_col_end < 0) {
            gi.col_span = static_cast<size_t>(-b.style.grid_col_end);
        } else if (b.style.grid_col_end > b.style.grid_col_start && b.style.grid_col_start > 0) {
            gi.col_span = static_cast<size_t>(b.style.grid_col_end - b.style.grid_col_start);
        }
        gi.col_span = std::clamp<size_t>(gi.col_span, 1U, num_cols);

        if (b.style.grid_row_end < 0) {
            gi.row_span = static_cast<size_t>(-b.style.grid_row_end);
        } else if (b.style.grid_row_end > b.style.grid_row_start && b.style.grid_row_start > 0) {
            gi.row_span = static_cast<size_t>(b.style.grid_row_end - b.style.grid_row_start);
        }
        gi.row_span = std::max<size_t>(1U, gi.row_span);

        if (b.style.grid_col_start > 0) {
            gi.col = std::min<size_t>(static_cast<size_t>(b.style.grid_col_start - 1), num_cols - gi.col_span);
            size_t r = (b.style.grid_row_start > 0) ? static_cast<size_t>(b.style.grid_row_start - 1) : 0U;
            while (!can_place(r, gi.col, gi.row_span, gi.col_span)) ++r;
            gi.row = r;
        } else {
            size_t search_r = cbox.style.grid_auto_flow_dense ? 0U : cursor_r;
            size_t search_c = cbox.style.grid_auto_flow_dense ? 0U : cursor_c;
            if (b.style.grid_row_start > 0) {
                search_r = static_cast<size_t>(b.style.grid_row_start - 1);
                search_c = 0U;
            }
            while (!can_place(search_r, search_c, gi.row_span, gi.col_span)) {
                ++search_c;
                if (search_c + gi.col_span > num_cols) {
                    search_c = 0U;
                    ++search_r;
                }
            }
            gi.row = search_r;
            gi.col = search_c;
            if (!cbox.style.grid_auto_flow_dense) {
                cursor_r = search_r;
                cursor_c = search_c + gi.col_span;
                if (cursor_c >= num_cols) {
                    cursor_c = 0U;
                    ++cursor_r;
                }
            }
        }
        mark_placed(gi.row, gi.col, gi.row_span, gi.col_span);
        max_rows = std::max(max_rows, gi.row + gi.row_span);
        placed.push_back(gi);
    }

    /* Resolve column track sizes (`fr` + explicit + auto) */
    std::vector<float> col_widths(num_cols, 0.0F);
    float fixed_cols_w = col_gap * static_cast<float>(num_cols - 1U);
    float total_fr_col = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (c < tmpl_col_count) {
            const float fw = track_fr_weight(tmpl_cols[c]);
            if (fw > 0.0F) {
                total_fr_col += fw;
            } else {
                col_widths[c] = track_base_px(tmpl_cols[c], content_width, 0.0F);
                fixed_cols_w += col_widths[c];
            }
        } else {
            total_fr_col += 1.0F;
        }
    }
    const float free_col_px = std::max(0.0F, content_width - fixed_cols_w);
    const float px_per_fr_col = total_fr_col > kEps ? (free_col_px / total_fr_col) : 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        const float fw = (c < tmpl_col_count) ? track_fr_weight(tmpl_cols[c]) : 1.0F;
        if (fw > 0.0F) {
            col_widths[c] = fw * px_per_fr_col;
        }
    }

    /* Layout each child at its spanned cell width and accumulate row track heights */
    std::vector<float> row_heights(max_rows, 0.0F);
    for (size_t r = 0U; r < max_rows; ++r) {
        if (r < tmpl_row_count && track_fr_weight(tmpl_rows[r]) <= 0.0F) {
            row_heights[r] = track_base_px(tmpl_rows[r], content_height, 0.0F);
        }
    }

    for (const GridPlacedItem& gi : placed) {
        float cell_w = col_gap * static_cast<float>(gi.col_span - 1U);
        for (size_t c = gi.col; c < gi.col + gi.col_span; ++c) cell_w += col_widths[c];
        tree->boxes[gi.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        layout_box_node(tree, styles, gi.box, cell_w, content_height, true, opts, depth + 1U);
        const float need_h = tree->boxes[gi.box].border_box.height + tree->boxes[gi.box].margin.top +
                             tree->boxes[gi.box].margin.bottom;
        if (gi.row_span == 1U) {
            row_heights[gi.row] = std::max(row_heights[gi.row], need_h);
        } else {
            float spanned_h = row_gap * static_cast<float>(gi.row_span - 1U);
            for (size_t r = gi.row; r < gi.row + gi.row_span; ++r) spanned_h += row_heights[r];
            if (need_h > spanned_h) {
                row_heights[gi.row + gi.row_span - 1U] += (need_h - spanned_h);
            }
        }
    }

    /* Distribute fr rows if container has definite height */
    if (has_definite_height && tmpl_row_count > 0U) {
        float fixed_rows_h = row_gap * static_cast<float>(max_rows > 0U ? max_rows - 1U : 0U);
        float total_fr_row = 0.0F;
        for (size_t r = 0U; r < max_rows; ++r) {
            const float fw = (r < tmpl_row_count) ? track_fr_weight(tmpl_rows[r]) : 0.0F;
            if (fw > 0.0F) total_fr_row += fw;
            else fixed_rows_h += row_heights[r];
        }
        const float px_per_fr_row =
            total_fr_row > kEps ? (std::max(0.0F, content_height - fixed_rows_h) / total_fr_row) : 0.0F;
        for (size_t r = 0U; r < max_rows; ++r) {
            const float fw = (r < tmpl_row_count) ? track_fr_weight(tmpl_rows[r]) : 0.0F;
            if (fw > 0.0F) row_heights[r] = std::max(row_heights[r], fw * px_per_fr_row);
        }
    }

    float total_tracks_h = row_gap * static_cast<float>(max_rows > 0U ? max_rows - 1U : 0U);
    for (const float rh : row_heights) total_tracks_h += rh;

    float extra_row_start = 0.0F;
    float extra_row_step = row_gap;
    if (has_definite_height && content_height > total_tracks_h && max_rows > 0U) {
        compute_just_offsets(cbox.style.align_content, content_height - total_tracks_h, max_rows,
                             row_gap, extra_row_start, extra_row_step);
    }

    std::vector<float> col_x(num_cols, cbox.content_box.x);
    for (size_t c = 1U; c < num_cols; ++c) col_x[c] = col_x[c - 1U] + col_widths[c - 1U] + col_gap;
    std::vector<float> row_y(max_rows, cbox.content_box.y + extra_row_start);
    for (size_t r = 1U; r < max_rows; ++r) {
        row_y[r] = row_y[r - 1U] + row_heights[r - 1U] + extra_row_step;
    }

    for (const GridPlacedItem& gi : placed) {
        BoxRecord& b = tree->boxes[gi.box];
        const float dst_x = col_x[gi.col] + b.margin.left;
        const float dst_y = row_y[gi.row] + b.margin.top;
        shift_box_subtree(tree, gi.box, dst_x - b.border_box.x, dst_y - b.border_box.y);
    }

    out_used_height = row_y.empty() ? 0.0F : (row_y.back() + row_heights.back() - cbox.content_box.y);
}

} /* namespace gravity::layout_internal */
