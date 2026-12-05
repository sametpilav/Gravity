#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kTableEps = 1e-4F;

struct TableCellEntry {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    size_t row = 0U;
    size_t col = 0U;
    size_t rowspan = 1U;
    size_t colspan = 1U;
    float min_w = 0.0F;
    float max_w = 0.0F;
    float explicit_w = -1.0F;
};

struct TableRowEntry {
    GravityBoxId row_box = GRAVITY_BOX_INVALID;
    std::vector<GravityBoxId> cells;
};

size_t parse_positive_attr(const GravityDocument* doc,
                           GravityNodeId node,
                           std::string_view attr_name) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return static_cast<size_t>(GRAVITY_TABLE_DEFAULT_SPAN);
    }
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom a = gravity_atom_lookup(atoms, attr_name.data(), attr_name.size());
    if (a == GRAVITY_ATOM_INVALID) return static_cast<size_t>(GRAVITY_TABLE_DEFAULT_SPAN);
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, a, &val) || val.data == nullptr || val.length == 0U) {
        return static_cast<size_t>(GRAVITY_TABLE_DEFAULT_SPAN);
    }
    char buf[32]{};
    const size_t n = std::min(val.length, sizeof(buf) - 1U);
    for (size_t i = 0U; i < n; ++i) buf[i] = val.data[i];
    const long parsed = std::strtol(buf, nullptr, GRAVITY_RADIX_DECIMAL);
    return static_cast<size_t>(
        std::clamp<long>(parsed, 1L, static_cast<long>(GRAVITY_CSS_MAX_INLINE_TRACKS)));
}

void collect_table_rows(const GravityLayoutTree* tree,
                        GravityBoxId cur,
                        std::vector<TableRowEntry>& out_rows) {
    std::vector<GravityBoxId> loose_cells;
    auto flush_loose = [&]() {
        if (loose_cells.empty()) return;
        out_rows.push_back(TableRowEntry{GRAVITY_BOX_INVALID, std::move(loose_cells)});
        loose_cells.clear();
    };

    for (GravityBoxId ch = tree->boxes[cur].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.kind == GRAVITY_BOX_TABLE_ROW) {
            flush_loose();
            TableRowEntry row;
            row.row_box = ch;
            for (GravityBoxId cell = cb.first_child;
                 cell != GRAVITY_BOX_INVALID;
                 cell = tree->boxes[cell].next_sibling) {
                if (tree->boxes[cell].kind == GRAVITY_BOX_TABLE_CELL ||
                    tree->boxes[cell].kind == GRAVITY_BOX_BLOCK) {
                    row.cells.push_back(cell);
                }
            }
            out_rows.push_back(std::move(row));
        } else if (cb.kind == GRAVITY_BOX_TABLE_CELL) {
            loose_cells.push_back(ch);
        } else if (cb.kind == GRAVITY_BOX_BLOCK || cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK) {
            /* Table row groups (<thead>, <tbody>, <tfoot>) map to block wrappers containing rows */
            flush_loose();
            collect_table_rows(tree, ch, out_rows);
        }
    }
    flush_loose();
}

void build_table_matrix(const GravityLayoutTree* tree,
                        const GravityDocument* doc_hint,
                        const GravityStyleTree* styles,
                        const std::vector<TableRowEntry>& rows,
                        const GravityLayoutOptions& opts,
                        float basis_width,
                        std::vector<TableCellEntry>& out_cells,
                        size_t& out_num_cols,
                        size_t& out_num_rows) {
    out_cells.clear();
    out_num_cols = 0U;
    out_num_rows = rows.size();
    if (rows.empty()) return;

    std::vector<std::vector<bool>> occupied(rows.size());
    auto is_occ = [&](size_t r, size_t c) -> bool {
        return r < occupied.size() && c < occupied[r].size() && occupied[r][c];
    };
    auto mark_occ = [&](size_t r, size_t c, size_t rs, size_t cs) {
        if (r + rs > occupied.size()) occupied.resize(r + rs);
        for (size_t rr = r; rr < r + rs; ++rr) {
            if (c + cs > occupied[rr].size()) occupied[rr].resize(c + cs, false);
            for (size_t cc = c; cc < c + cs; ++cc) occupied[rr][cc] = true;
        }
    };

    for (size_t r = 0U; r < rows.size(); ++r) {
        size_t c = 0U;
        for (const GravityBoxId cell_box : rows[r].cells) {
            while (is_occ(r, c)) ++c;
            const BoxRecord& cb = tree->boxes[cell_box];
            (void)styles;
            const size_t cs = parse_positive_attr(doc_hint, cb.dom_node, "colspan");
            const size_t rs = parse_positive_attr(doc_hint, cb.dom_node, "rowspan");

            TableCellEntry entry;
            entry.box = cell_box;
            entry.row = r;
            entry.col = c;
            entry.colspan = cs;
            entry.rowspan = rs;
            const IntrinsicSizes intr = compute_intrinsic_sizes(tree, cell_box, opts);
            const GravityEdgeSizes pad = resolve_edges_px(cb.style.padding, basis_width);
            const GravityEdgeSizes brd = resolve_edges_px(cb.style.border_width, basis_width);
            const float chrome_w = pad.left + pad.right + brd.left + brd.right;
            entry.min_w = std::max(intr.min_content_width, chrome_w);
            entry.max_w = std::max(intr.max_content_width, entry.min_w);
            if (cb.style.width.unit == GRAVITY_LEN_PX || cb.style.width.unit == GRAVITY_LEN_PERCENT ||
                cb.style.width.unit == GRAVITY_LEN_CALC) {
                float wpx = resolve_length_px(cb.style.width, basis_width, -1.0F);
                if (wpx >= 0.0F) {
                    if (cb.style.box_sizing == GRAVITY_BOX_SIZING_CONTENT_BOX) wpx += chrome_w;
                    entry.explicit_w = wpx;
                    entry.min_w = std::max(entry.min_w, wpx);
                    entry.max_w = std::max(entry.max_w, wpx);
                }
            }
            mark_occ(r, c, rs, cs);
            out_num_cols = std::max(out_num_cols, c + cs);
            out_num_rows = std::max(out_num_rows, r + rs);
            out_cells.push_back(entry);
            c += cs;
        }
    }
}

void solve_column_widths(const BoxRecord& tbox,
                         const std::vector<TableCellEntry>& cells,
                         size_t num_cols,
                         float avail_table_w,
                         bool shrink_to_content,
                         std::vector<float>& out_col_widths) {
    out_col_widths.assign(num_cols, 0.0F);
    if (num_cols == 0U) return;

    if (tbox.style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED) {
        std::vector<bool> fixed_set(num_cols, false);
        float fixed_sum = 0.0F;
        size_t auto_cnt = 0U;
        for (const TableCellEntry& ce : cells) {
            if (ce.row == 0U && ce.explicit_w >= 0.0F && ce.colspan == 1U && !fixed_set[ce.col]) {
                out_col_widths[ce.col] = ce.explicit_w;
                fixed_set[ce.col] = true;
                fixed_sum += ce.explicit_w;
            }
        }
        for (size_t c = 0U; c < num_cols; ++c) {
            if (!fixed_set[c]) ++auto_cnt;
        }
        const float each_auto =
            auto_cnt > 0U ? std::max(0.0F, avail_table_w - fixed_sum) / static_cast<float>(auto_cnt)
                          : 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (!fixed_set[c]) out_col_widths[c] = each_auto;
        }
        return;
    }

    /* CSS Table §17.5.2.2 Automatic table layout (two-pass min/max column solver) */
    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan == 1U) {
            col_min[ce.col] = std::max(col_min[ce.col], ce.min_w);
            col_max[ce.col] = std::max(col_max[ce.col], ce.max_w);
        }
    }
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan <= 1U) continue;
        float span_min = 0.0F;
        float span_max = 0.0F;
        for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
            span_min += col_min[c];
            span_max += col_max[c];
        }
        if (ce.min_w > span_min) {
            const float add = (ce.min_w - span_min) / static_cast<float>(ce.colspan);
            for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) col_min[c] += add;
        }
        if (ce.max_w > span_max) {
            const float add = (ce.max_w - span_max) / static_cast<float>(ce.colspan);
            for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) col_max[c] += add;
        }
    }

    float sum_min = 0.0F;
    float sum_max = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        col_max[c] = std::max(col_max[c], col_min[c]);
        sum_min += col_min[c];
        sum_max += col_max[c];
    }

    if (shrink_to_content && sum_max <= avail_table_w + kTableEps) {
        out_col_widths = col_max;
        return;
    }
    if (sum_min >= avail_table_w - kTableEps) {
        out_col_widths = col_min;
        return;
    }
    if (sum_max <= avail_table_w + kTableEps) {
        const float extra = avail_table_w - sum_max;
        const float per_col = extra / static_cast<float>(num_cols);
        for (size_t c = 0U; c < num_cols; ++c) out_col_widths[c] = col_max[c] + per_col;
        return;
    }
    const float diff_total = std::max(kTableEps, sum_max - sum_min);
    const float avail_excess = avail_table_w - sum_min;
    for (size_t c = 0U; c < num_cols; ++c) {
        out_col_widths[c] = col_min[c] + (col_max[c] - col_min[c]) * (avail_excess / diff_total);
    }
}

} /* namespace */

IntrinsicSizes compute_table_intrinsic_sizes(const GravityLayoutTree* tree,
                                             GravityBoxId table_box,
                                             const GravityLayoutOptions& opts) {
    IntrinsicSizes res{};
    if (table_box == GRAVITY_BOX_INVALID) return res;
    std::vector<TableRowEntry> rows;
    collect_table_rows(tree, table_box, rows);
    if (rows.empty()) return res;

    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    build_table_matrix(tree, nullptr, nullptr, rows, opts, 0.0F, cells, num_cols, num_rows);
    if (num_cols == 0U) return res;

    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan == 1U) {
            col_min[ce.col] = std::max(col_min[ce.col], ce.min_w);
            col_max[ce.col] = std::max(col_max[ce.col], ce.max_w);
        }
    }
    for (size_t c = 0U; c < num_cols; ++c) {
        res.min_content_width += col_min[c];
        res.max_content_width += std::max(col_min[c], col_max[c]);
    }
    const BoxRecord& tb = tree->boxes[table_box];
    const float h_spacing = (tb.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
                                ? 0.0F
                                : tb.style.border_spacing_x_px * static_cast<float>(num_cols + 1U);
    res.min_content_width += h_spacing;
    res.max_content_width += h_spacing;
    return res;
}

void layout_table_container(GravityLayoutTree* tree,
                            const GravityStyleTree* styles,
                            GravityBoxId container,
                            float content_width,
                            float content_height,
                            bool has_definite_width,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            float& out_used_height) {
    out_used_height = 0.0F;
    BoxRecord& tbox = tree->boxes[container];
    std::vector<TableRowEntry> rows;
    collect_table_rows(tree, container, rows);
    if (rows.empty()) return;

    /* Walk DOM ancestor/doc pointer indirectly via opts/styles is not stored,
       use nullptr safe span=1 unless we locate document if present; wait: check col/row spans! */
    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    build_table_matrix(tree, tree->document, styles, rows, opts, content_width, cells, num_cols,
                       num_rows);
    if (num_cols == 0U || num_rows == 0U) return;

    const bool collapsed = (tbox.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    const float h_gap = collapsed ? 0.0F : tbox.style.border_spacing_x_px;
    const float v_gap = collapsed ? 0.0F : tbox.style.border_spacing_y_px;
    const float total_h_spacing = h_gap * static_cast<float>(num_cols + 1U);
    const float avail_w = std::max(0.0F, content_width - total_h_spacing);

    std::vector<float> col_widths;
    solve_column_widths(tbox, cells, num_cols, avail_w, !has_definite_width, col_widths);

    float used_table_w = total_h_spacing;
    for (const float cw : col_widths) used_table_w += cw;
    if (!has_definite_width) {
        tree->boxes[container].content_box.width = std::min(content_width, used_table_w);
    }

    std::vector<float> col_x(num_cols, tree->boxes[container].content_box.x + h_gap);
    for (size_t c = 1U; c < num_cols; ++c) {
        col_x[c] = col_x[c - 1U] + col_widths[c - 1U] + h_gap;
    }

    std::vector<float> row_heights(num_rows, 0.0F);
    for (TableCellEntry& ce : cells) {
        float span_w = h_gap * static_cast<float>(ce.colspan > 0U ? ce.colspan - 1U : 0U);
        for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
            span_w += col_widths[c];
        }
        BoxRecord& cb = tree->boxes[ce.box];
        if (collapsed) {
            cb.style.margin = {};
        }
        cb.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const GravityCssLength saved_w = cb.style.width;
        const GravityCssBoxSizing saved_bs = cb.style.box_sizing;
        cb.style.width = GravityCssLength{GRAVITY_LEN_PX, span_w, 0.0F};
        cb.style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
        layout_box_node(tree, styles, ce.box, span_w, content_height, true, opts, depth + 1U);
        cb.style.width = saved_w;
        cb.style.box_sizing = saved_bs;

        if (ce.rowspan == 1U) {
            row_heights[ce.row] = std::max(row_heights[ce.row], tree->boxes[ce.box].border_box.height);
        }
    }

    /* Distribute height excess from multi-row rowspan cells across their final spanned row */
    for (const TableCellEntry& ce : cells) {
        if (ce.rowspan <= 1U) continue;
        float span_h = v_gap * static_cast<float>(ce.rowspan - 1U);
        for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
            span_h += row_heights[r];
        }
        const float cell_h = tree->boxes[ce.box].border_box.height;
        if (cell_h > span_h) {
            const size_t last_r = std::min(num_rows - 1U, ce.row + ce.rowspan - 1U);
            row_heights[last_r] += (cell_h - span_h);
        }
    }

    std::vector<float> row_y(num_rows, tree->boxes[container].content_box.y + v_gap);
    for (size_t r = 1U; r < num_rows; ++r) {
        row_y[r] = row_y[r - 1U] + row_heights[r - 1U] + v_gap;
    }

    /* Position row wrapper boxes */
    for (size_t r = 0U; r < rows.size(); ++r) {
        if (rows[r].row_box != GRAVITY_BOX_INVALID) {
            BoxRecord& rb = tree->boxes[rows[r].row_box];
            rb.border_box = GravityRect{tree->boxes[container].content_box.x, row_y[r],
                                        tree->boxes[container].content_box.width, row_heights[r]};
            rb.content_box = rb.border_box;
        }
    }

    /* Shift cells to final (col_x, row_y) and match spanned row height */
    for (const TableCellEntry& ce : cells) {
        BoxRecord& cb = tree->boxes[ce.box];
        float target_h = v_gap * static_cast<float>(ce.rowspan > 0U ? ce.rowspan - 1U : 0U);
        for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
            target_h += row_heights[r];
        }
        const float v_chrome = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
        cb.content_box.height = std::max(cb.content_box.height, std::max(0.0F, target_h - v_chrome));
        update_border_box_from_content(cb);

        shift_box_subtree(tree, ce.box, col_x[ce.col] - cb.border_box.x,
                          row_y[ce.row] - cb.border_box.y);
    }

    const float total_bottom =
        row_y.back() + row_heights.back() + v_gap - tree->boxes[container].content_box.y;
    out_used_height = std::max(0.0F, total_bottom);
}

} /* namespace gravity::layout_internal */
