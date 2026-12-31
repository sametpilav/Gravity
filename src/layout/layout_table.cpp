#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kTableEps = 1e-4F;
constexpr float kHalfBorder = 0.5F;
constexpr float kZeroPx = 0.0F;
constexpr size_t kInvalidCellIdx = ~static_cast<size_t>(0U);

constexpr float kPercentDiv = 100.0F;

struct TableCellEntry {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    size_t row = 0U;
    size_t col = 0U;
    size_t rowspan = 1U;
    size_t colspan = 1U;
    float min_w = 0.0F;
    float max_w = 0.0F;
    float unpct_max_w = 0.0F;
    float explicit_w = -1.0F;
    float pct_w = -1.0F;
    bool from_multi_colspan = false;
};

struct TableRowEntry {
    GravityBoxId row_box = GRAVITY_BOX_INVALID;
    GravityBoxId rowgroup_box = GRAVITY_BOX_INVALID;
    uint32_t group_id = 0U;
    std::vector<GravityBoxId> cells;
};

size_t parse_positive_attr(const GravityDocument* doc,
                           GravityNodeId node,
                           std::string_view attr_name,
                           bool allow_zero = false) noexcept {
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
    char* endp = nullptr;
    const long parsed = std::strtol(buf, &endp, GRAVITY_RADIX_DECIMAL);
    if (allow_zero && endp != buf && parsed == 0L) return 0U;
    return static_cast<size_t>(
        std::clamp<long>(parsed, 1L, static_cast<long>(GRAVITY_CSS_MAX_INLINE_TRACKS)));
}

enum class TableGroupRole : uint8_t {
    Body = 0U,
    Header = 1U,
    Footer = 2U
};

void push_oof_unique(std::vector<GravityBoxId>* out_oof, GravityBoxId box_id) {
    if (out_oof == nullptr || box_id == GRAVITY_BOX_INVALID) return;
    if (std::find(out_oof->begin(), out_oof->end(), box_id) == out_oof->end()) {
        out_oof->push_back(box_id);
    }
}

void collect_table_rows_bucketed(const GravityLayoutTree* tree,
                                 GravityBoxId cur,
                                 GravityBoxId rowgroup_box,
                                 TableGroupRole role,
                                 uint32_t group_id,
                                 uint32_t& next_group_id,
                                 bool* seen_header_group,
                                 bool* seen_footer_group,
                                 std::vector<TableRowEntry>& head_rows,
                                 std::vector<TableRowEntry>& body_rows,
                                 std::vector<TableRowEntry>& foot_rows,
                                 std::vector<GravityBoxId>& out_captions,
                                 std::vector<GravityBoxId>* out_oof) {
    std::vector<GravityBoxId> loose_cells;
    uint32_t loose_group_id = next_group_id++;
    auto target_vec = [&]() -> std::vector<TableRowEntry>& {
        if (role == TableGroupRole::Header) return head_rows;
        if (role == TableGroupRole::Footer) return foot_rows;
        return body_rows;
    };
    auto flush_loose = [&]() {
        if (loose_cells.empty()) return;
        target_vec().push_back(
            TableRowEntry{GRAVITY_BOX_INVALID, rowgroup_box, loose_group_id, std::move(loose_cells)});
        loose_cells.clear();
        loose_group_id = next_group_id++;
    };

    for (GravityBoxId ch = tree->boxes[cur].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb)) {
            push_oof_unique(out_oof, ch);
            continue;
        }
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN ||
            cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            continue;
        }
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_CAPTION) {
            flush_loose();
            out_captions.push_back(ch);
            continue;
        }
        if (cb.kind == GRAVITY_BOX_TABLE_ROW) {
            flush_loose();
            TableRowEntry row;
            row.row_box = ch;
            row.rowgroup_box = rowgroup_box;
            row.group_id = group_id;
            for (GravityBoxId cell = cb.first_child;
                 cell != GRAVITY_BOX_INVALID;
                 cell = tree->boxes[cell].next_sibling) {
                const BoxRecord& ccb = tree->boxes[cell];
                if (is_out_of_flow(ccb)) {
                    push_oof_unique(out_oof, cell);
                    continue;
                }
                if (ccb.kind == GRAVITY_BOX_TABLE_CELL || ccb.kind == GRAVITY_BOX_BLOCK) {
                    row.cells.push_back(cell);
                }
            }
            target_vec().push_back(std::move(row));
        } else if (cb.kind == GRAVITY_BOX_TABLE_CELL) {
            loose_cells.push_back(ch);
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP) {
            flush_loose();
            const bool first_hdr = (seen_header_group != nullptr && !(*seen_header_group));
            if (first_hdr) *seen_header_group = true;
            const uint32_t gid = next_group_id++;
            collect_table_rows_bucketed(
                tree, ch, ch, first_hdr ? TableGroupRole::Header : TableGroupRole::Body, gid,
                next_group_id, seen_header_group, seen_footer_group, head_rows, body_rows,
                foot_rows, out_captions, out_oof);
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) {
            flush_loose();
            const bool first_ftr = (seen_footer_group != nullptr && !(*seen_footer_group));
            if (first_ftr) *seen_footer_group = true;
            const uint32_t gid = next_group_id++;
            collect_table_rows_bucketed(
                tree, ch, ch, first_ftr ? TableGroupRole::Footer : TableGroupRole::Body, gid,
                next_group_id, seen_header_group, seen_footer_group, head_rows, body_rows,
                foot_rows, out_captions, out_oof);
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                   cb.kind == GRAVITY_BOX_BLOCK || cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK) {
            flush_loose();
            const GravityBoxId rg_id =
                (cb.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP) ? ch : rowgroup_box;
            const uint32_t gid = next_group_id++;
            collect_table_rows_bucketed(tree, ch, rg_id, TableGroupRole::Body, gid, next_group_id,
                                        seen_header_group, seen_footer_group, head_rows, body_rows,
                                        foot_rows, out_captions, out_oof);
        }
    }
    flush_loose();
}

struct TableColSpanBorder {
    size_t col_start = 0U;
    size_t col_span = 1U;
    GravityBoxId box_id = GRAVITY_BOX_INVALID;
    bool is_colgroup = false;
};

struct TableColumnHint {
    float explicit_w = -1.0F;
    float min_w = 0.0F;
    float max_w = std::numeric_limits<float>::infinity();
    float pct_w = -1.0F;
    bool has_definite_nonpct_pos = false;
    bool collapsed = false;
};

bool len_contains_pct(const GravityCssLength& l) noexcept {
    return l.unit == GRAVITY_LEN_PERCENT ||
           (l.unit == GRAVITY_LEN_CALC && std::fabs(l.percent) > kTableEps);
}

void extract_col_box_hint(const GravityLayoutTree* tree,
                          const GravityDocument* doc,
                          GravityBoxId col_box,
                          float basis_width,
                          TableColumnHint& out_hint) {
    out_hint = TableColumnHint{};
    const BoxRecord& cb = tree->boxes[col_box];
    const bool allow_pct = (basis_width > 0.0F);
    const bool w_has_pct = len_contains_pct(cb.style.width);
    const bool min_has_pct = len_contains_pct(cb.style.min_width);
    const bool max_has_pct = len_contains_pct(cb.style.max_width);
    bool html_w_nonpct = false;
    const bool w_is_mixed_calc_pct =
        (cb.style.width.unit == GRAVITY_LEN_CALC && w_has_pct);
    if (cb.style.width.unit == GRAVITY_LEN_PERCENT && cb.style.width.value > 0.0F) {
        out_hint.pct_w = cb.style.width.value;
    }
    if ((cb.style.width.unit == GRAVITY_LEN_PX || cb.style.width.unit == GRAVITY_LEN_PERCENT ||
         (cb.style.width.unit == GRAVITY_LEN_CALC && !w_is_mixed_calc_pct)) &&
        (!w_has_pct || allow_pct)) {
        const float w = resolve_box_prop_px(tree, col_box, "width", cb.style.width, basis_width, -1.0F);
        if (w >= 0.0F) out_hint.explicit_w = w;
    } else if (cb.style.width.unit == GRAVITY_LEN_AUTO && doc != nullptr &&
               cb.dom_node != GRAVITY_NODE_INVALID) {
        const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
        const GravityAtom wa = gravity_atom_lookup(atoms, "width", 5U);
        GravityStrSpan wsp{};
        if (wa != GRAVITY_ATOM_INVALID && gravity_dom_element_get_attr(doc, cb.dom_node, wa, &wsp) &&
            wsp.data != nullptr && wsp.length > 0U) {
            const std::string ws(wsp.data, wsp.length);
            char* ep = nullptr;
            const double dv = std::strtod(ws.c_str(), &ep);
            if (ep != ws.c_str() && std::isfinite(dv) && dv >= 0.0) {
                if (*ep == '%') {
                    if (basis_width > 0.0F) {
                        out_hint.explicit_w = static_cast<float>(dv / 100.0) * basis_width;
                        if (dv > 0.0) out_hint.pct_w = static_cast<float>(dv);
                    }
                } else {
                    out_hint.explicit_w = static_cast<float>(dv);
                    html_w_nonpct = true;
                }
            }
        }
    }
    if ((cb.style.min_width.unit == GRAVITY_LEN_PX || cb.style.min_width.unit == GRAVITY_LEN_PERCENT ||
         cb.style.min_width.unit == GRAVITY_LEN_CALC) &&
        (!min_has_pct || allow_pct)) {
        const float mw =
            resolve_box_prop_px(tree, col_box, "min-width", cb.style.min_width, basis_width, 0.0F);
        if (mw >= 0.0F) out_hint.min_w = mw;
    }
    if ((cb.style.max_width.unit == GRAVITY_LEN_PX || cb.style.max_width.unit == GRAVITY_LEN_PERCENT ||
         cb.style.max_width.unit == GRAVITY_LEN_CALC) &&
        (!max_has_pct || allow_pct)) {
        const float xw = resolve_box_prop_px(
            tree, col_box, "max-width", cb.style.max_width, basis_width,
            std::numeric_limits<float>::infinity());
        if (xw >= 0.0F) out_hint.max_w = xw;
    }
    if (out_hint.explicit_w >= 0.0F) {
        out_hint.explicit_w = std::max(out_hint.min_w, std::min(out_hint.explicit_w, out_hint.max_w));
    }
    const bool has_nonpct_w =
        (!w_has_pct &&
         (cb.style.width.unit == GRAVITY_LEN_PX || cb.style.width.unit == GRAVITY_LEN_CALC ||
          html_w_nonpct));
    const float eff_nonpct_w =
        has_nonpct_w ? out_hint.explicit_w : ((!min_has_pct && out_hint.min_w > 0.0F) ? out_hint.min_w : 0.0F);
    out_hint.has_definite_nonpct_pos = (eff_nonpct_w > kTableEps);
}

void collect_table_columns(const GravityLayoutTree* tree,
                           const GravityDocument* doc,
                           GravityBoxId table_box,
                           float basis_width,
                           std::vector<TableColumnHint>& out_cols,
                           std::vector<TableColSpanBorder>* out_span_borders = nullptr) {
    out_cols.clear();
    if (out_span_borders != nullptr) out_span_borders->clear();
    if (table_box == GRAVITY_BOX_INVALID) return;
    for (GravityBoxId ch = tree->boxes[table_box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
            const size_t span = parse_positive_attr(doc, cb.dom_node, "span");
            TableColumnHint hint{};
            extract_col_box_hint(tree, doc, ch, basis_width, hint);
            hint.collapsed = (cb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
            const size_t start_col = out_cols.size();
            for (size_t k = 0U; k < span && out_cols.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                if (out_span_borders != nullptr) {
                    out_span_borders->push_back(TableColSpanBorder{start_col + k, 1U, ch, false});
                }
                out_cols.push_back(hint);
            }
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            bool had_cols = false;
            TableColumnHint cg_hint{};
            extract_col_box_hint(tree, doc, ch, basis_width, cg_hint);
            const bool cg_collapsed = (cb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
            const size_t cg_start = out_cols.size();
            for (GravityBoxId gc = cb.first_child;
                 gc != GRAVITY_BOX_INVALID;
                 gc = tree->boxes[gc].next_sibling) {
                if (tree->boxes[gc].style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
                    had_cols = true;
                    const size_t span = parse_positive_attr(doc, tree->boxes[gc].dom_node, "span");
                    TableColumnHint hint{};
                    extract_col_box_hint(tree, doc, gc, basis_width, hint);
                    hint.collapsed = cg_collapsed ||
                                     (tree->boxes[gc].style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
                    if (hint.explicit_w < 0.0F && cg_hint.explicit_w >= 0.0F) {
                        hint.explicit_w = cg_hint.explicit_w;
                    }
                    if (!std::isfinite(hint.max_w) && std::isfinite(cg_hint.max_w)) {
                        hint.max_w = cg_hint.max_w;
                    }
                    const size_t c_start = out_cols.size();
                    for (size_t k = 0U; k < span && out_cols.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                        if (out_span_borders != nullptr) {
                            out_span_borders->push_back(
                                TableColSpanBorder{c_start + k, 1U, gc, false});
                        }
                        out_cols.push_back(hint);
                    }
                }
            }
            if (!had_cols) {
                const size_t span = parse_positive_attr(doc, cb.dom_node, "span");
                cg_hint.collapsed = cg_collapsed;
                for (size_t k = 0U; k < span && out_cols.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                    out_cols.push_back(cg_hint);
                }
                if (out_span_borders != nullptr && out_cols.size() > cg_start) {
                    out_span_borders->push_back(
                        TableColSpanBorder{cg_start, out_cols.size() - cg_start, ch, true});
                }
            } else if (out_span_borders != nullptr && out_cols.size() > cg_start) {
                out_span_borders->push_back(
                    TableColSpanBorder{cg_start, out_cols.size() - cg_start, ch, true});
            }
        }
    }
}

void collect_all_table_parts(const GravityLayoutTree* tree,
                           GravityBoxId table_box,
                           std::vector<TableRowEntry>& out_rows,
                           std::vector<GravityBoxId>& out_captions,
                           std::vector<GravityBoxId>* out_oof) {
    out_rows.clear();
    out_captions.clear();
    std::vector<TableRowEntry> head_rows;
    std::vector<TableRowEntry> body_rows;
    std::vector<TableRowEntry> foot_rows;
    bool seen_hdr = false;
    bool seen_ftr = false;
    uint32_t next_gid = 1U;
    const uint32_t root_gid = next_gid++;
    collect_table_rows_bucketed(tree, table_box, GRAVITY_BOX_INVALID, TableGroupRole::Body,
                                root_gid, next_gid, &seen_hdr, &seen_ftr, head_rows, body_rows,
                                foot_rows, out_captions, out_oof);
    out_rows.reserve(head_rows.size() + body_rows.size() + foot_rows.size());
    for (TableRowEntry& r : head_rows) out_rows.push_back(std::move(r));
    for (TableRowEntry& r : body_rows) out_rows.push_back(std::move(r));
    for (TableRowEntry& r : foot_rows) out_rows.push_back(std::move(r));
}

void build_table_topology(const GravityLayoutTree* tree,
                          const GravityDocument* doc_hint,
                          const std::vector<TableRowEntry>& rows,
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
        size_t group_end = r + 1U;
        while (group_end < rows.size() && rows[group_end].group_id == rows[r].group_id) {
            ++group_end;
        }
        const size_t max_rs_in_group = group_end - r;

        size_t c = 0U;
        for (const GravityBoxId cell_box : rows[r].cells) {
            while (is_occ(r, c)) ++c;
            const BoxRecord& cb = tree->boxes[cell_box];
            const size_t cs = parse_positive_attr(doc_hint, cb.dom_node, "colspan");
            const size_t raw_rs = parse_positive_attr(doc_hint, cb.dom_node, "rowspan", true);
            const size_t rs = (raw_rs == 0U) ? max_rs_in_group : std::min(raw_rs, max_rs_in_group);

            TableCellEntry entry;
            entry.box = cell_box;
            entry.row = r;
            entry.col = c;
            entry.colspan = cs;
            entry.from_multi_colspan = (cs > 1U);
            entry.rowspan = rs;
            mark_occ(r, c, rs, cs);
            out_num_cols = std::max(out_num_cols, c + cs);
            out_num_rows = std::max(out_num_rows, r + rs);
            out_cells.push_back(entry);
            c += cs;
        }
    }
}

void finalize_table_grid_and_merge_columns(bool fixed_layout,
                                           bool collapsed,
                                           std::vector<TableColumnHint>& col_hints,
                                           std::vector<TableCellEntry>& cells,
                                           size_t& num_cols) {
    const size_t explicit_col_cnt = col_hints.size();
    size_t col_hint_keep = fixed_layout ? explicit_col_cnt : num_cols;
    if (!fixed_layout && !collapsed) {
        double cum_pct = 0.0;
        std::vector<bool> has_eff_pct(explicit_col_cnt, false);
        for (size_t c = 0U; c < explicit_col_cnt; ++c) {
            if (col_hints[c].pct_w > kTableEps) {
                const double avail_pct = std::max(0.0, static_cast<double>(kPercentDiv) - cum_pct);
                if (avail_pct > static_cast<double>(kTableEps)) {
                    has_eff_pct[c] = true;
                    cum_pct += static_cast<double>(col_hints[c].pct_w);
                }
            }
        }
        for (size_t c = explicit_col_cnt; c > num_cols; --c) {
            const TableColumnHint& ch = col_hints[c - 1U];
            if (ch.has_definite_nonpct_pos || has_eff_pct[c - 1U]) {
                col_hint_keep = c;
                break;
            }
        }
    }
    if (col_hints.size() > col_hint_keep) col_hints.resize(col_hint_keep);
    num_cols = std::max(num_cols, col_hints.size());
    if (fixed_layout || num_cols <= col_hints.size() || cells.empty()) {
        return;
    }
    std::vector<bool> has_origin(num_cols, false);
    for (const TableCellEntry& ce : cells) {
        if (ce.col < num_cols) has_origin[ce.col] = true;
    }
    std::vector<bool> keep_col(num_cols, false);
    std::vector<size_t> col_map(num_cols, 0U);
    size_t kept_cnt = 0U;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (c < col_hints.size() || has_origin[c]) {
            keep_col[c] = true;
            col_map[c] = kept_cnt++;
        } else {
            col_map[c] = (kept_cnt > 0U) ? (kept_cnt - 1U) : 0U;
        }
    }
    if (kept_cnt == num_cols) return;
    for (TableCellEntry& ce : cells) {
        const size_t c0 = ce.col;
        const size_t c1 = std::min(num_cols, ce.col + ce.colspan);
        size_t new_c0 = kept_cnt;
        size_t new_span = 0U;
        for (size_t c = c0; c < c1; ++c) {
            if (keep_col[c]) {
                if (new_c0 == kept_cnt) new_c0 = col_map[c];
                ++new_span;
            }
        }
        ce.col = (new_c0 < kept_cnt) ? new_c0 : col_map[std::min(c0, num_cols - 1U)];
        ce.colspan = std::max<size_t>(1U, new_span);
    }
    num_cols = kept_cnt;
}

void distribute_row_span_excess(std::vector<float>& row_heights,
                                const std::vector<bool>& row_collapsed,
                                float v_gap,
                                size_t r_begin,
                                size_t r_end,
                                float target_h,
                                const std::vector<bool>* row_has_fixed_h = nullptr,
                                bool equal_when_all_zero = false,
                                bool prefer_zero_unconstrained = false) {
    if (r_end <= r_begin || r_end > row_heights.size()) return;
    size_t vis_cnt = 0U;
    double span_h_d = 0.0;
    double vis_base_d = 0.0;
    double auto_nonzero_d = 0.0;
    size_t auto_nonzero_cnt = 0U;
    size_t auto_total_cnt = 0U;
    size_t any_nonzero_cnt = 0U;
    std::vector<bool> auto_nonzero_rows(r_end - r_begin, false);
    std::vector<bool> auto_rows(r_end - r_begin, false);
    for (size_t r = r_begin; r < r_end; ++r) {
        ++vis_cnt;
        const double rh_d = static_cast<double>(row_heights[r]);
        span_h_d += rh_d;
        vis_base_d += rh_d;
        const bool is_fixed = (row_has_fixed_h != nullptr && r < row_has_fixed_h->size() &&
                               (*row_has_fixed_h)[r]);
        if (!is_fixed) {
            auto_rows[r - r_begin] = true;
            ++auto_total_cnt;
        }
        if (row_heights[r] > kTableEps) {
            ++any_nonzero_cnt;
            if (!is_fixed) {
                auto_nonzero_d += rh_d;
                ++auto_nonzero_cnt;
                auto_nonzero_rows[r - r_begin] = true;
            }
        }
    }
    (void)row_collapsed;
    if (vis_cnt > 1U) {
        span_h_d += static_cast<double>(v_gap) * static_cast<double>(vis_cnt - 1U);
    }
    if (vis_cnt == 0U || static_cast<double>(target_h) <= span_h_d + static_cast<double>(kTableEps)) {
        return;
    }
    double rem_d = static_cast<double>(target_h) - span_h_d;
    if (auto_nonzero_cnt > 0U && auto_nonzero_d > static_cast<double>(kTableEps)) {
        size_t rem_c = auto_nonzero_cnt;
        const double total_ex = rem_d;
        for (size_t r = r_begin; r < r_end; ++r) {
            if (auto_nonzero_rows[r - r_begin]) {
                const double share =
                    (rem_c == 1U)
                        ? rem_d
                        : total_ex * (static_cast<double>(row_heights[r]) / auto_nonzero_d);
                row_heights[r] = static_cast<float>(static_cast<double>(row_heights[r]) + share);
                rem_d -= share;
                --rem_c;
            }
        }
    } else if (prefer_zero_unconstrained && auto_total_cnt > 0U) {
        size_t rem_c = auto_total_cnt;
        const double eq = rem_d / static_cast<double>(auto_total_cnt);
        for (size_t r = r_begin; r < r_end; ++r) {
            if (auto_rows[r - r_begin]) {
                const double add = (rem_c == 1U) ? rem_d : eq;
                row_heights[r] = static_cast<float>(static_cast<double>(row_heights[r]) + add);
                rem_d -= add;
                --rem_c;
            }
        }
    } else if (vis_base_d > static_cast<double>(kTableEps) && any_nonzero_cnt > 0U) {
        size_t nonzero_rem = any_nonzero_cnt;
        const double total_ex = rem_d;
        for (size_t r = r_begin; r < r_end; ++r) {
            if (row_heights[r] > kTableEps) {
                const double share =
                    (nonzero_rem == 1U)
                        ? rem_d
                        : total_ex * (static_cast<double>(row_heights[r]) / vis_base_d);
                row_heights[r] = static_cast<float>(static_cast<double>(row_heights[r]) + share);
                rem_d -= share;
                --nonzero_rem;
            }
        }
    } else if (equal_when_all_zero) {
        size_t rem_c = vis_cnt;
        const double eq = rem_d / static_cast<double>(vis_cnt);
        for (size_t r = r_begin; r < r_end; ++r) {
            const double add = (rem_c == 1U) ? rem_d : eq;
            row_heights[r] = static_cast<float>(static_cast<double>(row_heights[r]) + add);
            rem_d -= add;
            --rem_c;
        }
    } else {
        row_heights[r_end - 1U] = static_cast<float>(static_cast<double>(row_heights[r_end - 1U]) + rem_d);
    }
}

struct VisualRowGroupRole {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    bool is_body = true;
    bool is_fixed = false;
    bool is_pct = false;
    float explicit_px = 0.0F;
};

void collect_ordered_rowgroup_roles(const GravityLayoutTree* tree,
                                    GravityBoxId container,
                                    bool has_definite_height,
                                    float content_height,
                                    std::vector<VisualRowGroupRole>& out_roles) {
    out_roles.clear();
    std::vector<GravityBoxId> hdr_rgs;
    std::vector<GravityBoxId> body_rgs;
    std::vector<GravityBoxId> ftr_rgs;
    bool seen_hdr = false;
    bool seen_ftr = false;
    for (GravityBoxId ch = tree->boxes[container].first_child; ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb)) continue;
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP) {
            if (!seen_hdr) {
                seen_hdr = true;
                hdr_rgs.push_back(ch);
            } else {
                body_rgs.push_back(ch);
            }
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) {
            if (!seen_ftr) {
                seen_ftr = true;
                ftr_rgs.push_back(ch);
            } else {
                body_rgs.push_back(ch);
            }
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP) {
            body_rgs.push_back(ch);
        }
    }
    auto append_rgs = [&](const std::vector<GravityBoxId>& ids, bool is_body_flag) {
        for (const GravityBoxId id : ids) {
            VisualRowGroupRole role{};
            role.box = id;
            role.is_body = is_body_flag;
            const GravityCssLength rgh = tree->boxes[id].style.height;
            const bool rgh_pct = len_contains_pct(rgh);
            if ((rgh.unit == GRAVITY_LEN_PX || rgh.unit == GRAVITY_LEN_PERCENT ||
                 rgh.unit == GRAVITY_LEN_CALC) &&
                (!rgh_pct || has_definite_height)) {
                role.is_fixed = true;
                role.is_pct = rgh_pct;
                const float raw_px = resolve_box_prop_px(
                    tree, id, "height", rgh, has_definite_height ? content_height : kZeroPx, kZeroPx);
                role.explicit_px = rgh_pct ? std::min(content_height, std::max(kZeroPx, raw_px))
                                           : std::max(kZeroPx, raw_px);
            }
            out_roles.push_back(role);
        }
    };
    append_rgs(hdr_rgs, false);
    append_rgs(body_rgs, true);
    append_rgs(ftr_rgs, false);
}

const VisualRowGroupRole* find_rowgroup_role(const std::vector<VisualRowGroupRole>& roles,
                                             GravityBoxId rg_box) noexcept {
    if (rg_box == GRAVITY_BOX_INVALID) return nullptr;
    for (const VisualRowGroupRole& r : roles) {
        if (r.box == rg_box) return &r;
    }
    return nullptr;
}

struct ExcessDistItem {
    bool is_body = true;
    bool is_fixed = false;
    bool is_pct = false;
    bool allow_all_section_excess = false;
    float* height_ptr = nullptr;
};

void distribute_table_excess_uniform(double rem_excess_d,
                                     std::vector<ExcessDistItem>& items) noexcept {
    if (rem_excess_d <= static_cast<double>(kTableEps) || items.empty()) return;
    auto matches_tier = [](const ExcessDistItem& it, int tier) noexcept -> bool {
        switch (tier) {
            case 0: return (it.is_body || it.allow_all_section_excess) && !it.is_fixed;
            case 1: return it.is_body && !it.is_pct;
            case 2: return it.is_body;
            case 3: return !it.is_fixed;
            case 4: return !it.is_pct;
            default: return true;
        }
    };
    for (int tier = 0; tier < 6; ++tier) {
        size_t match_cnt = 0U;
        double weight_sum_d = 0.0;
        for (const ExcessDistItem& it : items) {
            if (matches_tier(it, tier)) {
                ++match_cnt;
                weight_sum_d += static_cast<double>(*it.height_ptr);
            }
        }
        if (match_cnt == 0U) continue;
        const bool use_weights = (weight_sum_d > static_cast<double>(kTableEps));
        size_t rem_cnt = match_cnt;
        const double total_ex_d = rem_excess_d;
        for (ExcessDistItem& it : items) {
            if (!matches_tier(it, tier)) continue;
            const double old_h = static_cast<double>(*it.height_ptr);
            const double add =
                (rem_cnt == 1U)
                    ? rem_excess_d
                    : (use_weights ? (total_ex_d * (old_h / weight_sum_d))
                                   : (total_ex_d / static_cast<double>(match_cnt)));
            *it.height_ptr = static_cast<float>(old_h + add);
            rem_excess_d -= (static_cast<double>(*it.height_ptr) - old_h);
            --rem_cnt;
        }
        return;
    }
}

void resolve_row_explicit_heights_and_apply_groups(
    const GravityLayoutTree* tree,
    const std::vector<TableRowEntry>& rows,
    const std::vector<VisualRowGroupRole>& rg_roles,
    const std::vector<bool>& row_collapsed,
    float v_gap,
    bool has_definite_height,
    float content_height,
    std::vector<float>& row_heights,
    std::vector<bool>& row_has_fixed_h,
    std::vector<bool>& row_has_pct_h,
    bool resolve_rows_phase,
    bool apply_groups_phase) {
    const size_t n = row_heights.size();
    if (resolve_rows_phase) {
        std::vector<float> rg_rem_pct(rg_roles.size(), kPercentDiv);
        float tbl_rem_pct = kPercentDiv;
        for (size_t r = 0U; r < rows.size() && r < n; ++r) {
            if (rows[r].row_box == GRAVITY_BOX_INVALID) continue;
            const GravityCssLength rh = tree->boxes[rows[r].row_box].style.height;
            const bool rh_pct = len_contains_pct(rh);
            const VisualRowGroupRole* rgr = find_rowgroup_role(rg_roles, rows[r].rowgroup_box);
            const bool rg_nonpct_def = (rgr != nullptr && rgr->is_fixed && !rgr->is_pct);
            const bool pct_basis_def = rg_nonpct_def || has_definite_height;
            if ((rh.unit == GRAVITY_LEN_PX || rh.unit == GRAVITY_LEN_PERCENT ||
                 rh.unit == GRAVITY_LEN_CALC) &&
                (!rh_pct || pct_basis_def)) {
                row_has_fixed_h[r] = true;
                if (rh_pct) {
                    row_has_pct_h[r] = true;
                    const float basis = rg_nonpct_def ? rgr->explicit_px : content_height;
                    float raw_px = resolve_box_prop_px(tree, rows[r].row_box, "height", rh, basis, kZeroPx);
                    float* rem_p = &tbl_rem_pct;
                    if (rg_nonpct_def && !rg_roles.empty()) {
                        const size_t ridx = static_cast<size_t>(rgr - rg_roles.data());
                        rem_p = &rg_rem_pct[ridx];
                    }
                    const float max_allowed = std::max(kZeroPx, basis * (*rem_p / kPercentDiv));
                    raw_px = std::min(max_allowed, std::max(kZeroPx, raw_px));
                    if (basis > kTableEps) {
                        *rem_p = std::max(kZeroPx, *rem_p - (raw_px / basis) * kPercentDiv);
                    }
                    if (raw_px > kZeroPx) row_heights[r] = std::max(row_heights[r], raw_px);
                } else {
                    const float r_px = resolve_box_prop_px(tree, rows[r].row_box, "height", rh, kZeroPx, kZeroPx);
                    if (r_px > kZeroPx) row_heights[r] = std::max(row_heights[r], r_px);
                }
            }
        }
    }
    if (apply_groups_phase) {
        for (size_t r = 0U; r < rows.size() && r < n;) {
            const GravityBoxId rg = rows[r].rowgroup_box;
            size_t r_end = r + 1U;
            while (r_end < rows.size() && r_end < n && rows[r_end].rowgroup_box == rg) ++r_end;
            if (const VisualRowGroupRole* rgr = find_rowgroup_role(rg_roles, rg)) {
                if (rgr->is_fixed && rgr->explicit_px > kZeroPx) {
                    distribute_row_span_excess(row_heights, row_collapsed, v_gap, r, r_end,
                                               rgr->explicit_px, &row_has_fixed_h, true, true);
                }
            }
            r = r_end;
        }
    }
}

struct CollapsedEdge {
    GravityCssBorderStyle style = GRAVITY_BORDER_NONE;
    float width = 0.0F;
    GravityCssColor color{};
    uint8_t origin_prio = 0U; /* 5=cell, 4=row, 3=rowgroup, 2=col, 1=colgroup, 0=table */
};

float floor_collapsed_width(float w) noexcept {
    return (w >= 1.0F) ? std::floor(w + kTableEps) : w;
}

int collapsed_style_rank(GravityCssBorderStyle st) noexcept {
    switch (st) {
        case GRAVITY_BORDER_DOUBLE: return 8;
        case GRAVITY_BORDER_SOLID: return 7;
        case GRAVITY_BORDER_DASHED: return 6;
        case GRAVITY_BORDER_DOTTED: return 5;
        case GRAVITY_BORDER_RIDGE: return 4;
        case GRAVITY_BORDER_OUTSET: return 3;
        case GRAVITY_BORDER_GROOVE: return 2;
        case GRAVITY_BORDER_INSET: return 1;
        default: return 0;
    }
}

CollapsedEdge resolve_winning_collapsed_edge(CollapsedEdge a, CollapsedEdge b) noexcept {
    if (a.style == GRAVITY_BORDER_HIDDEN || b.style == GRAVITY_BORDER_HIDDEN) {
        return CollapsedEdge{GRAVITY_BORDER_HIDDEN, 0.0F, {}, 5U};
    }
    if (a.style == GRAVITY_BORDER_NONE) return b;
    if (b.style == GRAVITY_BORDER_NONE) return a;
    const float aw = floor_collapsed_width(a.width);
    const float bw = floor_collapsed_width(b.width);
    if (aw > bw + kTableEps) return a;
    if (bw > aw + kTableEps) return b;
    const int ra = collapsed_style_rank(a.style);
    const int rb = collapsed_style_rank(b.style);
    if (ra != rb) return (ra > rb) ? a : b;
    return (a.origin_prio >= b.origin_prio) ? a : b;
}

CollapsedEdge make_collapsed_edge(const BoxRecord& br,
                                  size_t side,
                                  const GravityEdgeSizes& ew,
                                  uint8_t prio) noexcept {
    const float raw_w =
        (side == 0U) ? ew.top : ((side == 1U) ? ew.right : ((side == 2U) ? ew.bottom : ew.left));
    const float w = floor_collapsed_width(raw_w);
    const GravityCssColor col =
        (side == 0U) ? br.style.border_top_color
                     : ((side == 1U) ? br.style.border_right_color
                                     : ((side == 2U) ? br.style.border_bottom_color
                                                     : br.style.border_left_color));
    const GravityCssBorderStyle st = br.style.border_style[side];
    return CollapsedEdge{
        st, (st == GRAVITY_BORDER_NONE || st == GRAVITY_BORDER_HIDDEN) ? 0.0F : w, col, prio};
}

void resolve_collapsed_border_grid(const GravityLayoutTree* tree,
                                   GravityBoxId container,
                                   const std::vector<TableRowEntry>& rows,
                                   const std::vector<TableColSpanBorder>& col_span_borders,
                                   const std::vector<TableCellEntry>& cells,
                                   size_t num_cols,
                                   size_t num_rows,
                                   float pct_basis,
                                   bool tbl_rtl,
                                   std::vector<CollapsedEdge>& h_lattice,
                                   std::vector<CollapsedEdge>& v_lattice,
                                   float (&out_outer_max)[4],
                                   std::vector<float>* out_cell_h_half_brd) {
    constexpr size_t kBT = 0U, kBR = 1U, kBB = 2U, kBL = 3U;
    for (float& om : out_outer_max) om = 0.0F;
    h_lattice.assign((num_rows + 1U) * num_cols, CollapsedEdge{});
    v_lattice.assign(num_rows * (num_cols + 1U), CollapsedEdge{});
    std::vector<size_t> grid_map(num_rows * num_cols, kInvalidCellIdx);
    std::vector<GravityEdgeSizes> orig_bw(cells.size());
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        orig_bw[ci] = resolve_edges_px(tree->boxes[ce.box].style.border_width, pct_basis);
        for (size_t rr = ce.row; rr < ce.row + ce.rowspan && rr < num_rows; ++rr) {
            for (size_t cc = ce.col; cc < ce.col + ce.colspan && cc < num_cols; ++cc) {
                grid_map[rr * num_cols + cc] = ci;
            }
        }
    }
    const GravityEdgeSizes tbl_brd =
        resolve_edges_px(tree->boxes[container].style.border_width, pct_basis);
    auto phys_to_log_col = [&](size_t vc) noexcept -> size_t {
        return tbl_rtl ? (num_cols - 1U - vc) : vc;
    };

    for (size_t rb = 0U; rb <= num_rows; ++rb) {
        for (size_t vc = 0U; vc < num_cols; ++vc) {
            const size_t lc = phys_to_log_col(vc);
            CollapsedEdge win{};
            if (rb == 0U) {
                win = resolve_winning_collapsed_edge(
                    win, make_collapsed_edge(tree->boxes[container], kBT, tbl_brd, 0U));
            }
            if (rb == num_rows) {
                win = resolve_winning_collapsed_edge(
                    win, make_collapsed_edge(tree->boxes[container], kBB, tbl_brd, 0U));
            }
            if (rb == 0U || rb == num_rows) {
                for (const TableColSpanBorder& csb : col_span_borders) {
                    if (lc >= csb.col_start && lc < csb.col_start + csb.col_span) {
                        const BoxRecord& cbox_b = tree->boxes[csb.box_id];
                        const GravityEdgeSizes cbw =
                            resolve_edges_px(cbox_b.style.border_width, pct_basis);
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(cbox_b, (rb == 0U) ? kBT : kBB, cbw,
                                                     csb.is_colgroup ? 1U : 2U));
                    }
                }
            }
            if (rb > 0U) {
                const size_t ra = rb - 1U;
                if (ra < rows.size()) {
                    if (rows[ra].row_box != GRAVITY_BOX_INVALID) {
                        const BoxRecord& rbx = tree->boxes[rows[ra].row_box];
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(
                                     rbx, kBB, resolve_edges_px(rbx.style.border_width, pct_basis), 4U));
                    }
                    if (rows[ra].rowgroup_box != GRAVITY_BOX_INVALID &&
                        (ra + 1U >= rows.size() || rows[ra + 1U].group_id != rows[ra].group_id)) {
                        const BoxRecord& rgb = tree->boxes[rows[ra].rowgroup_box];
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(
                                     rgb, kBB, resolve_edges_px(rgb.style.border_width, pct_basis), 3U));
                    }
                }
                const size_t ci_up = grid_map[ra * num_cols + lc];
                if (ci_up != kInvalidCellIdx && cells[ci_up].row + cells[ci_up].rowspan == rb) {
                    win = resolve_winning_collapsed_edge(
                        win, make_collapsed_edge(tree->boxes[cells[ci_up].box], kBB, orig_bw[ci_up], 5U));
                }
            }
            if (rb < num_rows) {
                if (rb < rows.size()) {
                    if (rows[rb].row_box != GRAVITY_BOX_INVALID) {
                        const BoxRecord& rbx = tree->boxes[rows[rb].row_box];
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(
                                     rbx, kBT, resolve_edges_px(rbx.style.border_width, pct_basis), 4U));
                    }
                    if (rows[rb].rowgroup_box != GRAVITY_BOX_INVALID &&
                        (rb == 0U || rows[rb - 1U].group_id != rows[rb].group_id)) {
                        const BoxRecord& rgb = tree->boxes[rows[rb].rowgroup_box];
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(
                                     rgb, kBT, resolve_edges_px(rgb.style.border_width, pct_basis), 3U));
                    }
                }
                const size_t ci_dn = grid_map[rb * num_cols + lc];
                if (ci_dn != kInvalidCellIdx && cells[ci_dn].row == rb) {
                    win = resolve_winning_collapsed_edge(
                        win, make_collapsed_edge(tree->boxes[cells[ci_dn].box], kBT, orig_bw[ci_dn], 5U));
                }
            }
            h_lattice[rb * num_cols + vc] = win;
        }
    }

    for (size_t r = 0U; r < num_rows; ++r) {
        for (size_t bc = 0U; bc <= num_cols; ++bc) {
            CollapsedEdge win{};
            if (bc == 0U || bc == num_cols) {
                const size_t side = (bc == 0U) ? kBL : kBR;
                win = resolve_winning_collapsed_edge(
                    win, make_collapsed_edge(tree->boxes[container], side, tbl_brd, 0U));
                if (r < rows.size()) {
                    if (rows[r].row_box != GRAVITY_BOX_INVALID) {
                        const BoxRecord& rbx = tree->boxes[rows[r].row_box];
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(
                                     rbx, side, resolve_edges_px(rbx.style.border_width, pct_basis), 4U));
                    }
                    if (rows[r].rowgroup_box != GRAVITY_BOX_INVALID) {
                        const BoxRecord& rgb = tree->boxes[rows[r].rowgroup_box];
                        win = resolve_winning_collapsed_edge(
                            win, make_collapsed_edge(
                                     rgb, side, resolve_edges_px(rgb.style.border_width, pct_basis), 3U));
                    }
                }
            }
            for (const TableColSpanBorder& csb : col_span_borders) {
                const size_t c0 = csb.col_start;
                const size_t c1 = csb.col_start + csb.col_span;
                const size_t phys_left_b = tbl_rtl ? (num_cols - c1) : c0;
                const size_t phys_right_b = tbl_rtl ? (num_cols - c0) : c1;
                const BoxRecord& cbx = tree->boxes[csb.box_id];
                const GravityEdgeSizes cbw = resolve_edges_px(cbx.style.border_width, pct_basis);
                const uint8_t pr = csb.is_colgroup ? 1U : 2U;
                if (bc == phys_left_b) {
                    win = resolve_winning_collapsed_edge(win, make_collapsed_edge(cbx, kBL, cbw, pr));
                }
                if (bc == phys_right_b) {
                    win = resolve_winning_collapsed_edge(win, make_collapsed_edge(cbx, kBR, cbw, pr));
                }
            }
            auto check_left_neighbor = [&]() {
                if (bc > 0U) {
                    const size_t lc_l = phys_to_log_col(bc - 1U);
                    const size_t ci_l = grid_map[r * num_cols + lc_l];
                    if (ci_l != kInvalidCellIdx) {
                        const size_t end_phys_b =
                            tbl_rtl ? (num_cols - cells[ci_l].col) : (cells[ci_l].col + cells[ci_l].colspan);
                        if (end_phys_b == bc) {
                            win = resolve_winning_collapsed_edge(
                                win, make_collapsed_edge(tree->boxes[cells[ci_l].box], kBR, orig_bw[ci_l], 5U));
                        }
                    }
                }
            };
            auto check_right_neighbor = [&]() {
                if (bc < num_cols) {
                    const size_t lc_r = phys_to_log_col(bc);
                    const size_t ci_r = grid_map[r * num_cols + lc_r];
                    if (ci_r != kInvalidCellIdx) {
                        const size_t start_phys_b =
                            tbl_rtl ? (num_cols - (cells[ci_r].col + cells[ci_r].colspan)) : cells[ci_r].col;
                        if (start_phys_b == bc) {
                            win = resolve_winning_collapsed_edge(
                                win, make_collapsed_edge(tree->boxes[cells[ci_r].box], kBL, orig_bw[ci_r], 5U));
                        }
                    }
                }
            };
            if (tbl_rtl) {
                check_right_neighbor();
                check_left_neighbor();
            } else {
                check_left_neighbor();
                check_right_neighbor();
            }
            v_lattice[r * (num_cols + 1U) + bc] = win;
        }
    }

    for (size_t vc = 0U; vc < num_cols; ++vc) {
        out_outer_max[kBT] = std::max(out_outer_max[kBT], h_lattice[0U * num_cols + vc].width);
        out_outer_max[kBB] = std::max(out_outer_max[kBB], h_lattice[num_rows * num_cols + vc].width);
    }
    for (size_t r = 0U; r < num_rows; ++r) {
        out_outer_max[kBL] = std::max(out_outer_max[kBL], v_lattice[r * (num_cols + 1U) + 0U].width);
        out_outer_max[kBR] = std::max(out_outer_max[kBR], v_lattice[r * (num_cols + 1U) + num_cols].width);
    }
    if (out_cell_h_half_brd != nullptr) {
        out_cell_h_half_brd->assign(cells.size(), 0.0F);
        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            const TableCellEntry& ce = cells[ci];
            const size_t vc0 = tbl_rtl ? (num_cols - (ce.col + ce.colspan)) : ce.col;
            const size_t vc1 = vc0 + ce.colspan;
            CollapsedEdge el{}, er{};
            for (size_t rr = ce.row; rr < ce.row + ce.rowspan && rr < num_rows; ++rr) {
                el = resolve_winning_collapsed_edge(el, v_lattice[rr * (num_cols + 1U) + vc0]);
                er = resolve_winning_collapsed_edge(er, v_lattice[rr * (num_cols + 1U) + vc1]);
            }
            const float hl = (el.style == GRAVITY_BORDER_HIDDEN || el.style == GRAVITY_BORDER_NONE)
                                 ? 0.0F
                                 : (el.width * kHalfBorder);
            const float hr = (er.style == GRAVITY_BORDER_HIDDEN || er.style == GRAVITY_BORDER_NONE)
                                 ? 0.0F
                                 : (er.width * kHalfBorder);
            (*out_cell_h_half_brd)[ci] = hl + hr;
        }
    }
}

void populate_table_cell_sizes(const GravityLayoutTree* tree,
                               const GravityStyleTree* styles,
                               const GravityLayoutOptions& opts,
                               bool collapsed_half_estimate,
                               bool fixed_layout,
                               float basis_width,
                               std::vector<TableCellEntry>& cells,
                               const std::vector<float>* resolved_cell_h_half_brd = nullptr,
                               bool zero_min_for_fixed_auto = false) {
    (void)styles;
    for (size_t idx = 0U; idx < cells.size(); ++idx) {
        TableCellEntry& entry = cells[idx];
        const BoxRecord& cb = tree->boxes[entry.box];
        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, entry.box, opts);
        const GravityEdgeSizes pad = resolve_edges_px(cb.style.padding, 0.0F);
        const GravityEdgeSizes brd = resolve_edges_px(cb.style.border_width, basis_width);
        const float uncollapsed_brd_h = brd.left + brd.right;
        const bool has_res_brd =
            (resolved_cell_h_half_brd != nullptr && idx < resolved_cell_h_half_brd->size());
        const float brd_h = has_res_brd
                                ? (*resolved_cell_h_half_brd)[idx]
                                : uncollapsed_brd_h * (collapsed_half_estimate ? kHalfBorder : 1.0F);
        const float chrome_w = pad.left + pad.right + brd_h;
        const float min_content_adj =
            has_res_brd
                ? (intr.min_content_width - uncollapsed_brd_h + brd_h)
                : (intr.min_content_width -
                   (collapsed_half_estimate ? uncollapsed_brd_h * kHalfBorder : 0.0F));
        const float max_content_adj =
            has_res_brd
                ? (intr.max_content_width - uncollapsed_brd_h + brd_h)
                : (intr.max_content_width -
                   (collapsed_half_estimate ? uncollapsed_brd_h * kHalfBorder : 0.0F));
        entry.min_w = (zero_min_for_fixed_auto) ? chrome_w : std::max(min_content_adj, chrome_w);
        entry.max_w = std::max(max_content_adj, entry.min_w);
        entry.unpct_max_w = entry.max_w;
        const bool mixed_auto_calc =
            (cb.style.width.unit == GRAVITY_LEN_CALC &&
             std::fabs(cb.style.width.percent) > kTableEps &&
             (!fixed_layout || std::fabs(cb.style.width.value) > kTableEps));
        if (!mixed_auto_calc &&
            (cb.style.width.unit == GRAVITY_LEN_PX || cb.style.width.unit == GRAVITY_LEN_PERCENT ||
             cb.style.width.unit == GRAVITY_LEN_CALC)) {
            if (cb.style.width.unit == GRAVITY_LEN_PERCENT && cb.style.width.value > 0.0F) {
                entry.pct_w = cb.style.width.value;
            }
            float wpx = resolve_box_prop_px(tree, entry.box, "width", cb.style.width, basis_width, -1.0F);
            if (wpx >= 0.0F) {
                if (cb.style.box_sizing == GRAVITY_BOX_SIZING_CONTENT_BOX &&
                    ((fixed_layout && entry.colspan == 1U) || cb.style.width.unit != GRAVITY_LEN_PERCENT)) {
                    wpx += chrome_w;
                }
                entry.explicit_w = wpx;
                if (fixed_layout) {
                    entry.min_w = wpx;
                    entry.max_w = wpx;
                } else if (cb.style.width.unit != GRAVITY_LEN_PERCENT) {
                    entry.max_w = std::max(entry.min_w, wpx);
                }
                if (cb.style.width.unit != GRAVITY_LEN_PERCENT) {
                    entry.unpct_max_w = entry.max_w;
                }
            }
        }
        /* CSS Tables 3: apply non-percentage min-width/max-width bounds on cells after explicit width */
        const bool min_nonpct =
            (cb.style.min_width.unit == GRAVITY_LEN_PX ||
             (cb.style.min_width.unit == GRAVITY_LEN_CALC &&
              std::fabs(cb.style.min_width.percent) <= kTableEps));
        float cell_min_cap = chrome_w;
        if (min_nonpct) {
            float mw = resolve_box_prop_px(tree, entry.box, "min-width", cb.style.min_width,
                                           basis_width, 0.0F);
            if (mw >= 0.0F) {
                if (cb.style.box_sizing == GRAVITY_BOX_SIZING_CONTENT_BOX) mw += chrome_w;
                cell_min_cap = std::max(cell_min_cap, mw);
            }
        }
        const bool max_nonpct =
            (cb.style.max_width.unit == GRAVITY_LEN_PX ||
             (cb.style.max_width.unit == GRAVITY_LEN_CALC &&
              std::fabs(cb.style.max_width.percent) <= kTableEps));
        float cell_max_cap = std::numeric_limits<float>::infinity();
        if (max_nonpct) {
            float xw = resolve_box_prop_px(tree, entry.box, "max-width", cb.style.max_width,
                                           basis_width, std::numeric_limits<float>::infinity());
            if (xw >= 0.0F && std::isfinite(xw)) {
                if (cb.style.box_sizing == GRAVITY_BOX_SIZING_CONTENT_BOX) xw += chrome_w;
                cell_max_cap = std::max(cell_min_cap, xw);
            }
        }
        entry.min_w = std::max(cell_min_cap, std::min(entry.min_w, cell_max_cap));
        entry.max_w = std::max(cell_min_cap, std::min(entry.max_w, cell_max_cap));
        entry.unpct_max_w = std::max(cell_min_cap, std::min(entry.unpct_max_w, cell_max_cap));
        if (entry.explicit_w >= 0.0F) {
            entry.explicit_w = std::max(cell_min_cap, std::min(entry.explicit_w, cell_max_cap));
        }
    }
}

float compute_pct_expanded_table_width(float sum_max,
                                       const std::vector<float>& col_pct,
                                       const std::vector<float>& col_unpct_max,
                                       const std::vector<float>& col_max,
                                       float cap_limit,
                                       bool has_cap) noexcept {
    float pct_req_w = sum_max;
    float sum_pct = 0.0F;
    float nonpct_max_sum = 0.0F;
    const size_t n = col_pct.size();
    for (size_t c = 0U; c < n; ++c) {
        if (col_pct[c] > kTableEps) {
            const float frac = col_pct[c] / kPercentDiv;
            if (col_unpct_max[c] > kTableEps) {
                pct_req_w = std::max(pct_req_w, col_unpct_max[c] / frac);
            }
            sum_pct += col_pct[c];
        } else {
            nonpct_max_sum += col_max[c];
        }
    }
    if (sum_pct > kTableEps && nonpct_max_sum > kTableEps) {
        if (sum_pct >= kPercentDiv - kTableEps) {
            if (has_cap) pct_req_w = cap_limit;
        } else {
            pct_req_w = std::max(pct_req_w, nonpct_max_sum / (1.0F - sum_pct / kPercentDiv));
        }
    }
    const float expanded = std::max(sum_max, pct_req_w);
    return has_cap ? std::min(cap_limit, expanded) : expanded;
}

void distribute_colspan_intrinsic_widths(const std::vector<TableCellEntry>& cells,
                                         const std::vector<bool>& col_sized,
                                         size_t num_cols,
                                         float h_gap,
                                         std::vector<float>& col_min,
                                         std::vector<float>& col_max,
                                         std::vector<float>& col_unpct_max,
                                         std::vector<float>& col_pct) noexcept {
    /* CSS Tables 3 §4.4: first redistribute colspan percentage widths onto spanned non-percentage columns. */
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan <= 1U || ce.pct_w <= kTableEps) continue;
        const size_t c_end = std::min(num_cols, ce.col + ce.colspan);
        float existing_pct = 0.0F;
        size_t nonpct_auto_cnt = 0U;
        size_t nonpct_any_cnt = 0U;
        for (size_t c = ce.col; c < c_end; ++c) {
            if (col_pct[c] > kTableEps) {
                existing_pct += col_pct[c];
            } else {
                ++nonpct_any_cnt;
                if (!col_sized[c]) ++nonpct_auto_cnt;
            }
        }
        if (ce.pct_w > existing_pct + kTableEps && nonpct_any_cnt > 0U) {
            const bool use_auto = (nonpct_auto_cnt > 0U);
            const size_t target_pct_cnt = use_auto ? nonpct_auto_cnt : nonpct_any_cnt;
            const float share_pct = (ce.pct_w - existing_pct) / static_cast<float>(target_pct_cnt);
            for (size_t c = ce.col; c < c_end; ++c) {
                if (col_pct[c] <= kTableEps && (!use_auto || !col_sized[c])) {
                    col_pct[c] = share_pct;
                }
            }
        }
    }

    for (const TableCellEntry& ce : cells) {
        if (ce.colspan <= 1U) continue;
        const size_t c_end = std::min(num_cols, ce.col + ce.colspan);
        const size_t span_cnt = (c_end > ce.col) ? (c_end - ce.col) : 0U;
        if (span_cnt <= 1U) continue;
        const float inner_gaps = h_gap * static_cast<float>(span_cnt - 1U);
        float span_min = 0.0F;
        size_t unsized_cnt = 0U;
        float span_pct_sum = 0.0F;
        size_t pct_cnt = 0U;
        size_t nonpct_cnt = 0U;
        for (size_t c = ce.col; c < c_end; ++c) {
            span_min += col_min[c];
            if (!col_sized[c]) ++unsized_cnt;
            if (col_pct[c] > kTableEps) {
                span_pct_sum += col_pct[c];
                ++pct_cnt;
            } else {
                ++nonpct_cnt;
            }
        }
        const size_t target_cnt = (unsized_cnt > 0U) ? unsized_cnt : span_cnt;
        if (target_cnt == 0U) continue;
        auto apply_pct_excess = [&](std::vector<float>& vec, float req_total, float& rem_amt,
                                    bool is_min_pass) noexcept {
            std::vector<float> pct_def(span_cnt, 0.0F);
            float pct_def_sum = 0.0F;
            for (size_t c = ce.col; c < c_end; ++c) {
                if (col_pct[c] > kTableEps) {
                    const float target_c = req_total * (col_pct[c] / kPercentDiv);
                    const float d = std::max(0.0F, target_c - vec[c]);
                    pct_def[c - ce.col] = d;
                    pct_def_sum += d;
                }
            }
            if (pct_def_sum > kTableEps) {
                const float scale = std::min(1.0F, rem_amt / pct_def_sum);
                float used = 0.0F;
                for (size_t c = ce.col; c < c_end; ++c) {
                    if (pct_def[c - ce.col] > 0.0F) {
                        const float add = pct_def[c - ce.col] * scale;
                        vec[c] += add;
                        if (!is_min_pass) col_unpct_max[c] += add;
                        used += add;
                    }
                }
                rem_amt = std::max(0.0F, rem_amt - used);
            }
            if (rem_amt <= kTableEps) return;
            size_t nonpct_unsized_cnt = 0U;
            for (size_t c = ce.col; c < c_end; ++c) {
                if (col_pct[c] <= kTableEps && !col_sized[c]) ++nonpct_unsized_cnt;
            }
            const bool can_give_nonpct =
                (nonpct_cnt > 0U) && (is_min_pass || nonpct_unsized_cnt > 0U || unsized_cnt == 0U);
            if (can_give_nonpct) {
                const bool restrict_unsized = (!is_min_pass && nonpct_unsized_cnt > 0U);
                const size_t target_np_cnt = restrict_unsized ? nonpct_unsized_cnt : nonpct_cnt;
                if (is_min_pass) {
                    float nonpct_room = 0.0F;
                    for (size_t c = ce.col; c < c_end; ++c) {
                        if (col_pct[c] <= kTableEps) {
                            nonpct_room += std::max(0.0F, col_max[c] - col_min[c]);
                        }
                    }
                    if (nonpct_room > kTableEps) {
                        const float fill = std::min(rem_amt, nonpct_room);
                        for (size_t c = ce.col; c < c_end; ++c) {
                            if (col_pct[c] <= kTableEps) {
                                const float r = std::max(0.0F, col_max[c] - col_min[c]);
                                if (r > kTableEps) vec[c] += fill * (r / nonpct_room);
                            }
                        }
                        rem_amt = std::max(0.0F, rem_amt - fill);
                    }
                }
                if (rem_amt > kTableEps) {
                    float nonpct_wsum = 0.0F;
                    for (size_t c = ce.col; c < c_end; ++c) {
                        if (col_pct[c] <= kTableEps && (!restrict_unsized || !col_sized[c])) {
                            nonpct_wsum += col_max[c];
                        }
                    }
                    for (size_t c = ce.col; c < c_end; ++c) {
                        if (col_pct[c] <= kTableEps && (!restrict_unsized || !col_sized[c])) {
                            const float share = (nonpct_wsum > kTableEps)
                                                    ? rem_amt * (col_max[c] / nonpct_wsum)
                                                    : (rem_amt / static_cast<float>(target_np_cnt));
                            vec[c] += share;
                            if (!is_min_pass) col_unpct_max[c] += share;
                        }
                    }
                }
            } else {
                for (size_t c = ce.col; c < c_end; ++c) {
                    if (col_pct[c] > kTableEps && (is_min_pass || unsized_cnt == 0U || !col_sized[c])) {
                        const float add = rem_amt * (col_pct[c] / span_pct_sum);
                        vec[c] += add;
                        if (!is_min_pass) col_unpct_max[c] += add;
                    }
                }
            }
        };

        const float req_min = std::max(0.0F, ce.min_w - inner_gaps);
        if (req_min > span_min + kTableEps) {
            float rem_min = req_min - span_min;
            if (pct_cnt > 0U && span_pct_sum > kTableEps) {
                /* CSS Tables 3: honor each percentage column's min share req_min * (pct/100) before non-% columns */
                apply_pct_excess(col_min, req_min, rem_min, true);
            } else {
                float room_sum = 0.0F;
                for (size_t c = ce.col; c < c_end; ++c) {
                    room_sum += std::max(0.0F, col_max[c] - col_min[c]);
                }
                if (room_sum > kTableEps) {
                    const float fill = std::min(rem_min, room_sum);
                    for (size_t c = ce.col; c < c_end; ++c) {
                        const float r = std::max(0.0F, col_max[c] - col_min[c]);
                        if (r > kTableEps) col_min[c] += fill * (r / room_sum);
                    }
                    rem_min = std::max(0.0F, rem_min - fill);
                }
                if (rem_min > kTableEps) {
                    float max_wsum = 0.0F;
                    for (size_t c = ce.col; c < c_end; ++c) {
                        if (unsized_cnt == 0U || !col_sized[c]) max_wsum += col_max[c];
                    }
                    for (size_t c = ce.col; c < c_end; ++c) {
                        if (unsized_cnt == 0U || !col_sized[c]) {
                            const float add = (max_wsum > kTableEps)
                                                  ? rem_min * (col_max[c] / max_wsum)
                                                  : (rem_min / static_cast<float>(target_cnt));
                            col_min[c] += add;
                        }
                    }
                }
            }
            for (size_t c = ce.col; c < c_end; ++c) {
                col_max[c] = std::max(col_max[c], col_min[c]);
                col_unpct_max[c] = std::max(col_unpct_max[c], col_min[c]);
            }
        }
        float cur_span_max = 0.0F;
        for (size_t c = ce.col; c < c_end; ++c) cur_span_max += col_max[c];
        const float req_max = std::max(0.0F, ce.max_w - inner_gaps);
        if ((unsized_cnt > 0U || ce.explicit_w >= 0.0F) && req_max > cur_span_max + kTableEps) {
            float excess_max = req_max - cur_span_max;
            if (pct_cnt > 0U && span_pct_sum > kTableEps) {
                apply_pct_excess(col_max, req_max, excess_max, false);
            } else {
                float weight_sum = 0.0F;
                for (size_t c = ce.col; c < c_end; ++c) {
                    if (unsized_cnt == 0U || !col_sized[c]) weight_sum += col_max[c];
                }
                for (size_t c = ce.col; c < c_end; ++c) {
                    if (unsized_cnt == 0U || !col_sized[c]) {
                        const float share = (weight_sum > kTableEps)
                                                ? excess_max * (col_max[c] / weight_sum)
                                                : (excess_max / static_cast<float>(target_cnt));
                        col_max[c] += share;
                        col_unpct_max[c] += share;
                    }
                }
            }
        }
    }
}

void solve_column_widths(const BoxRecord& tbox,
                         const std::vector<TableCellEntry>& cells,
                         const std::vector<TableColumnHint>& col_hints,
                         size_t num_cols,
                         float h_gap,
                         float avail_table_w,
                         bool shrink_to_content,
                         std::vector<float>& out_col_widths,
                         bool ignore_pct_expansion = false) {
    out_col_widths.assign(num_cols, 0.0F);
    if (num_cols == 0U) return;

    if (!shrink_to_content && tbox.style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED) {
        std::vector<bool> fixed_set(num_cols, false);
        std::vector<bool> is_pct_col(num_cols, false);
        float fixed_sum = 0.0F;
        size_t auto_cnt = 0U;
        for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
            if (col_hints[c].pct_w > 0.0F) {
                out_col_widths[c] = avail_table_w * (col_hints[c].pct_w / kPercentDiv);
                fixed_set[c] = true;
                is_pct_col[c] = true;
                fixed_sum += out_col_widths[c];
            } else if (col_hints[c].explicit_w >= 0.0F) {
                out_col_widths[c] = col_hints[c].explicit_w;
                fixed_set[c] = true;
                is_pct_col[c] = false;
                fixed_sum += col_hints[c].explicit_w;
            }
        }
        for (const TableCellEntry& ce : cells) {
            if (ce.row == 0U && ce.explicit_w >= 0.0F && ce.colspan == 1U && !fixed_set[ce.col]) {
                out_col_widths[ce.col] = ce.explicit_w;
                fixed_set[ce.col] = true;
                is_pct_col[ce.col] = (ce.pct_w > 0.0F);
                fixed_sum += ce.explicit_w;
            }
        }
        for (const TableCellEntry& ce : cells) {
            if (ce.row == 0U && ce.explicit_w >= 0.0F && ce.colspan > 1U) {
                const size_t c_end = std::min(num_cols, ce.col + ce.colspan);
                size_t unfixed_cnt = 0U;
                float existing_sum = 0.0F;
                for (size_t c = ce.col; c < c_end; ++c) {
                    if (fixed_set[c]) existing_sum += out_col_widths[c];
                    else ++unfixed_cnt;
                }
                if (unfixed_cnt > 0U) {
                    const float inner_gaps =
                        (ce.pct_w > 0.0F) ? 0.0F : (h_gap * static_cast<float>((c_end - ce.col) - 1U));
                    const float rem_w = std::max(0.0F, ce.explicit_w - inner_gaps - existing_sum);
                    const float each_w = rem_w / static_cast<float>(unfixed_cnt);
                    for (size_t c = ce.col; c < c_end; ++c) {
                        if (!fixed_set[c]) {
                            out_col_widths[c] = each_w;
                            fixed_set[c] = true;
                            is_pct_col[c] = (ce.pct_w > 0.0F);
                            fixed_sum += each_w;
                        }
                    }
                }
            }
        }
        float nonpct_fixed_sum = 0.0F;
        float pct_fixed_sum = 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (fixed_set[c]) {
                if (is_pct_col[c]) pct_fixed_sum += out_col_widths[c];
                else nonpct_fixed_sum += out_col_widths[c];
            } else {
                ++auto_cnt;
            }
        }
        if (pct_fixed_sum > kTableEps && fixed_sum > avail_table_w + kTableEps) {
            const float rem_for_pct = std::max(0.0F, avail_table_w - nonpct_fixed_sum);
            if (rem_for_pct < pct_fixed_sum - kTableEps) {
                const float scale = rem_for_pct / pct_fixed_sum;
                fixed_sum = nonpct_fixed_sum;
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (fixed_set[c] && is_pct_col[c]) {
                        out_col_widths[c] *= scale;
                        fixed_sum += out_col_widths[c];
                    }
                }
            }
        }
        if (auto_cnt > 0U) {
            const float each_auto =
                std::max(0.0F, avail_table_w - fixed_sum) / static_cast<float>(auto_cnt);
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!fixed_set[c]) out_col_widths[c] = each_auto;
            }
        } else if (avail_table_w > fixed_sum + kTableEps) {
            const float excess = avail_table_w - fixed_sum;
            float nonpct_sum = 0.0F;
            float pct_sum = 0.0F;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (out_col_widths[c] > kTableEps) {
                    if (is_pct_col[c]) pct_sum += out_col_widths[c];
                    else nonpct_sum += out_col_widths[c];
                }
            }
            if (nonpct_sum > kTableEps) {
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (!is_pct_col[c] && out_col_widths[c] > kTableEps) {
                        out_col_widths[c] += excess * (out_col_widths[c] / nonpct_sum);
                    }
                }
            } else if (pct_sum > kTableEps) {
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (is_pct_col[c] && out_col_widths[c] > kTableEps) {
                        out_col_widths[c] += excess * (out_col_widths[c] / pct_sum);
                    }
                }
            } else {
                const float eq = excess / static_cast<float>(num_cols);
                for (size_t c = 0U; c < num_cols; ++c) out_col_widths[c] += eq;
            }
        }
        return;
    }

    /* CSS Table §17.5.2.2 Automatic table layout (two-pass min/max column solver) */
    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    std::vector<float> col_unpct_max(num_cols, 0.0F);
    std::vector<float> col_pct(num_cols, 0.0F);
    std::vector<float> col_cap(num_cols, std::numeric_limits<float>::infinity());
    std::vector<bool> col_sized(num_cols, false);
    std::vector<float> col_constrained_max(num_cols, 0.0F);
    for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
        const TableColumnHint& ch = col_hints[c];
        if (ch.min_w > 0.0F) col_min[c] = std::max(col_min[c], ch.min_w);
        if (ch.pct_w > 0.0F) col_pct[c] = std::max(col_pct[c], ch.pct_w);
        if (ch.explicit_w >= 0.0F && ch.pct_w <= 0.0F) {
            col_constrained_max[c] = std::max(col_constrained_max[c], ch.explicit_w);
            col_max[c] = std::max(col_max[c], ch.explicit_w);
            col_unpct_max[c] = std::max(col_unpct_max[c], ch.explicit_w);
            col_sized[c] = true;
        }
        if (std::isfinite(ch.max_w)) col_cap[c] = ch.max_w;
    }
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan == 1U) {
            col_min[ce.col] = std::max(col_min[ce.col], ce.min_w);
            if (ce.explicit_w >= 0.0F && !ce.from_multi_colspan && ce.pct_w <= 0.0F) {
                col_sized[ce.col] = true;
                col_constrained_max[ce.col] = std::max(col_constrained_max[ce.col], ce.max_w);
            }
            if (ce.pct_w > 0.0F) col_pct[ce.col] = std::max(col_pct[ce.col], ce.pct_w);
            col_max[ce.col] = std::max(col_max[ce.col], ce.max_w);
            col_unpct_max[ce.col] = std::max(col_unpct_max[ce.col], ce.unpct_max_w);
        }
    }
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_sized[c]) {
            col_max[c] = std::max(col_min[c], col_constrained_max[c]);
            if (col_pct[c] <= 0.0F) col_unpct_max[c] = col_max[c];
        }
    }
    distribute_colspan_intrinsic_widths(cells, col_sized, num_cols, h_gap, col_min, col_max,
                                        col_unpct_max, col_pct);

    std::vector<float> eff_col_pct(num_cols, 0.0F);
    {
        float rem_pct = kPercentDiv;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (col_pct[c] > kTableEps && rem_pct > kTableEps) {
                eff_col_pct[c] = std::min(col_pct[c], rem_pct);
                rem_pct = std::max(0.0F, rem_pct - eff_col_pct[c]);
            }
        }
    }

    float sum_min = 0.0F;
    float sum_max = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (std::isfinite(col_cap[c])) {
            col_max[c] = std::min(col_max[c], std::max(col_min[c], col_cap[c]));
        }
        col_max[c] = std::max(col_max[c], col_min[c]);
        sum_min += col_min[c];
        sum_max += col_max[c];
    }

    float effective_target_w = avail_table_w;
    if (shrink_to_content && !ignore_pct_expansion) {
        effective_target_w = compute_pct_expanded_table_width(
            sum_max, eff_col_pct, col_unpct_max, col_max, avail_table_w, true);
    }

    if (shrink_to_content && sum_max <= avail_table_w + kTableEps &&
        effective_target_w <= sum_max + kTableEps) {
        out_col_widths = col_max;
        if (ignore_pct_expansion) {
            float pct_surplus = 0.0F;
            size_t auto_cnt = 0U;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (eff_col_pct[c] > kTableEps) {
                    const float pct_px = sum_max * (eff_col_pct[c] / kPercentDiv);
                    const float target_c = std::max(col_min[c], std::min(out_col_widths[c], pct_px));
                    if (target_c < out_col_widths[c] - kTableEps) {
                        pct_surplus += (out_col_widths[c] - target_c);
                        out_col_widths[c] = target_c;
                    }
                } else if (!col_sized[c]) {
                    ++auto_cnt;
                }
            }
            if (pct_surplus > kTableEps && auto_cnt > 0U) {
                const float add_each = pct_surplus / static_cast<float>(auto_cnt);
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (eff_col_pct[c] <= kTableEps && !col_sized[c]) {
                        out_col_widths[c] += add_each;
                    }
                }
            }
        }
        return;
    }
    if (sum_min >= effective_target_w - kTableEps) {
        out_col_widths = col_min;
        return;
    }
    float sum_pct_aware_max = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        float target_max = col_max[c];
        if (!shrink_to_content && eff_col_pct[c] > kTableEps) {
            const float pct_px = effective_target_w * (eff_col_pct[c] / kPercentDiv);
            const float capped_pct = std::isfinite(col_cap[c]) ? std::min(pct_px, col_cap[c]) : pct_px;
            target_max = std::max(target_max, capped_pct);
        }
        sum_pct_aware_max += target_max;
    }
    if (sum_pct_aware_max <= effective_target_w + kTableEps) {
        float extra = effective_target_w - sum_max;
        std::vector<bool> capped(num_cols, false);
        out_col_widths = col_max;
        if (extra > kTableEps) {
            float pct_add_sum = 0.0F;
            std::vector<float> pct_want(num_cols, 0.0F);
            for (size_t c = 0U; c < num_cols; ++c) {
                if (eff_col_pct[c] > kTableEps && out_col_widths[c] < col_cap[c] - kTableEps) {
                    const float target_c =
                        std::min(col_cap[c], effective_target_w * (eff_col_pct[c] / kPercentDiv));
                    if (target_c > out_col_widths[c] + kTableEps) {
                        pct_want[c] = target_c - out_col_widths[c];
                        pct_add_sum += pct_want[c];
                    }
                }
            }
            if (pct_add_sum > kTableEps) {
                const float scale = std::min(1.0F, extra / pct_add_sum);
                float spent = 0.0F;
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (pct_want[c] > 0.0F) {
                        const float add = pct_want[c] * scale;
                        out_col_widths[c] += add;
                        spent += add;
                    }
                }
                extra = std::max(0.0F, extra - spent);
            }
        }
        for (size_t iter = 0U; iter < num_cols + 2U && extra > kTableEps; ++iter) {
            bool any_uncapped_auto = false;
            bool any_uncapped_fixed = false;
            size_t uncapped_cnt = 0U;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!capped[c] && out_col_widths[c] < col_cap[c] - kTableEps) {
                    ++uncapped_cnt;
                    const bool is_pct = (eff_col_pct[c] > kTableEps);
                    if (!col_sized[c] && !is_pct) any_uncapped_auto = true;
                    else if (col_sized[c] && !is_pct) any_uncapped_fixed = true;
                }
            }
            if (uncapped_cnt == 0U) {
                float wsum = 0.0F;
                for (size_t c = 0U; c < num_cols; ++c) wsum += out_col_widths[c];
                for (size_t c = 0U; c < num_cols; ++c) {
                    out_col_widths[c] += (wsum > kTableEps)
                                             ? extra * (out_col_widths[c] / wsum)
                                             : (extra / static_cast<float>(num_cols));
                }
                break;
            }
            size_t active_cnt = 0U;
            float weight_sum = 0.0F;
            auto is_active_col = [&](size_t c) noexcept -> bool {
                if (capped[c] || out_col_widths[c] >= col_cap[c] - kTableEps) return false;
                if (any_uncapped_auto) return !col_sized[c] && eff_col_pct[c] <= kTableEps;
                if (any_uncapped_fixed) return col_sized[c] && eff_col_pct[c] <= kTableEps;
                return true;
            };
            for (size_t c = 0U; c < num_cols; ++c) {
                if (is_active_col(c)) {
                    ++active_cnt;
                    weight_sum += out_col_widths[c];
                }
            }
            if (active_cnt == 0U) break;
            float used_add = 0.0F;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (is_active_col(c)) {
                    const float share = (weight_sum > kTableEps)
                                            ? extra * (out_col_widths[c] / weight_sum)
                                            : (extra / static_cast<float>(active_cnt));
                    const float room = col_cap[c] - out_col_widths[c];
                    const float add = std::min(share, std::max(0.0F, room));
                    out_col_widths[c] += add;
                    used_add += add;
                    if (out_col_widths[c] >= col_cap[c] - kTableEps) capped[c] = true;
                }
            }
            extra = std::max(0.0F, extra - used_add);
            if (used_add <= kTableEps) break;
        }
        return;
    }
    if (!shrink_to_content) {
        /* Guess 0 -> Guess 1: percent columns grow toward eff_col_pct * avail_table_w */
        std::vector<float> g1 = col_min;
        float sum_g1 = 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (eff_col_pct[c] > kTableEps) {
                const float pct_px = avail_table_w * (eff_col_pct[c] / kPercentDiv);
                const float cap_px = std::isfinite(col_cap[c]) ? std::min(pct_px, col_cap[c]) : pct_px;
                g1[c] = std::max(col_min[c], cap_px);
            }
            sum_g1 += g1[c];
        }
        if (avail_table_w <= sum_g1 + kTableEps) {
            const float denom = std::max(kTableEps, sum_g1 - sum_min);
            const float ex = std::max(0.0F, avail_table_w - sum_min);
            for (size_t c = 0U; c < num_cols; ++c) {
                out_col_widths[c] = col_min[c] + (g1[c] - col_min[c]) * (ex / denom);
            }
            return;
        }
        /* Guess 1 -> Guess 2: fixed (non-percent constrained) columns grow to col_max */
        std::vector<float> g2 = g1;
        float sum_g2 = 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (col_sized[c] && eff_col_pct[c] <= kTableEps) {
                g2[c] = std::max(g1[c], col_max[c]);
            }
            sum_g2 += g2[c];
        }
        if (avail_table_w <= sum_g2 + kTableEps) {
            const float denom = std::max(kTableEps, sum_g2 - sum_g1);
            const float ex = std::max(0.0F, avail_table_w - sum_g1);
            for (size_t c = 0U; c < num_cols; ++c) {
                out_col_widths[c] = g1[c] + (g2[c] - g1[c]) * (ex / denom);
            }
            return;
        }
        /* Guess 2 -> Guess 3: remaining auto/all columns grow toward col_max */
        std::vector<float> g3 = g2;
        float sum_g3 = 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            g3[c] = std::max(g2[c], col_max[c]);
            sum_g3 += g3[c];
        }
        const float denom = std::max(kTableEps, sum_g3 - sum_g2);
        const float ex = std::max(0.0F, avail_table_w - sum_g2);
        for (size_t c = 0U; c < num_cols; ++c) {
            out_col_widths[c] = g2[c] + (g3[c] - g2[c]) * (ex / denom);
        }
    } else {
        const float diff_total = std::max(kTableEps, sum_max - sum_min);
        const float avail_excess = avail_table_w - sum_min;
        for (size_t c = 0U; c < num_cols; ++c) {
            out_col_widths[c] = col_min[c] + (col_max[c] - col_min[c]) * (avail_excess / diff_total);
        }
    }
}

} /* namespace */

IntrinsicSizes compute_table_intrinsic_sizes(const GravityLayoutTree* tree,
                                             GravityBoxId table_box,
                                             const GravityLayoutOptions& opts) {
    IntrinsicSizes res{};
    if (table_box == GRAVITY_BOX_INVALID) return res;
    std::vector<TableRowEntry> rows;
    std::vector<GravityBoxId> captions;
    collect_all_table_parts(tree, table_box, rows, captions, nullptr);
    for (const GravityBoxId cap : captions) {
        const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
        res.min_content_width = std::max(res.min_content_width, ci.min_content_width);
        res.max_content_width = std::max(res.max_content_width, ci.max_content_width);
    }
    const BoxRecord& tb = tree->boxes[table_box];
    const bool tb_collapsed = (tb.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    const GravityComputedStyleExt* tb_intr_ex = box_ext(tree, table_box);
    const bool tb_has_cs_w =
        (tb_intr_ex != nullptr &&
         (tb_intr_ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U);
    const bool tb_fixed =
        (tb.style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED) &&
        ((tb.style.width.unit != GRAVITY_LEN_AUTO && tb.style.width.unit != GRAVITY_LEN_NONE &&
          tb.style.width.unit != GRAVITY_LEN_MAX_CONTENT) ||
         tb_has_cs_w);
    const GravityEdgeSizes tbl_pad = tb_collapsed ? GravityEdgeSizes{} : resolve_edges_px(tb.style.padding, kZeroPx);
    const GravityEdgeSizes tbl_brd = resolve_edges_px(tb.style.border_width, kZeroPx);
    const float tbl_chrome = tbl_pad.left + tbl_pad.right + tbl_brd.left + tbl_brd.right;
    constexpr float kFixedPctTableBasePx =
        static_cast<float>(GRAVITY_LAYOUT_FIXED_PCT_TABLE_PREF_BASE_PX);
    auto apply_explicit_and_fixed_prefs = [&]() noexcept {
        if (tb.style.width.unit == GRAVITY_LEN_PX && tb.style.width.value >= 0.0F) {
            const float expl_bw = (tb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                      ? tb.style.width.value
                                      : (tb.style.width.value + tbl_chrome);
            res.min_content_width = std::max(res.min_content_width, expl_bw);
            res.max_content_width = std::max(res.max_content_width, expl_bw);
        }
        if (tb_fixed && tb.style.width.unit == GRAVITY_LEN_PERCENT && tb.style.width.value > 0.0F) {
            const float pref_w = kFixedPctTableBasePx * (tb.style.width.value / kPercentDiv);
            res.max_content_width = std::max(res.max_content_width, pref_w);
        }
    };

    if (rows.empty()) {
        res.min_content_width += tbl_chrome;
        res.max_content_width += tbl_chrome;
        apply_explicit_and_fixed_prefs();
        return res;
    }

    const GravityComputedStyleExt* tb_ex = box_ext(tree, table_box);
    const bool tb_vert = (tb_ex != nullptr && is_vertical_writing_mode(tb_ex->writing_mode));
    if (tb_vert) {
        std::vector<TableCellEntry> v_cells;
        size_t v_cols = 0U;
        size_t v_rows = 0U;
        build_table_topology(tree, tree->document, rows, v_cells, v_cols, v_rows);
        if (v_rows == 0U) {
            res.min_content_width += tbl_chrome;
            res.max_content_width += tbl_chrome;
            apply_explicit_and_fixed_prefs();
            return res;
        }
        populate_table_cell_sizes(tree, tree->styles, opts, tb_collapsed, tb_fixed, kZeroPx, v_cells);
        std::vector<float> r_min(v_rows, 0.0F);
        std::vector<float> r_max(v_rows, 0.0F);
        for (size_t r = 0U; r < rows.size() && r < v_rows; ++r) {
            if (rows[r].row_box != GRAVITY_BOX_INVALID) {
                const BoxRecord& rb = tree->boxes[rows[r].row_box];
                if ((rb.style.width.unit == GRAVITY_LEN_PX || rb.style.width.unit == GRAVITY_LEN_CALC) &&
                    !len_contains_pct(rb.style.width)) {
                    const float rw = std::max(0.0F, resolve_box_prop_px(tree, rows[r].row_box, "width", rb.style.width, 0.0F, 0.0F));
                    r_min[r] = std::max(r_min[r], rw);
                    r_max[r] = std::max(r_max[r], rw);
                }
            }
        }
        for (const TableCellEntry& ce : v_cells) {
            if (ce.rowspan == 1U && ce.row < v_rows) {
                r_min[ce.row] = std::max(r_min[ce.row], ce.min_w);
                if (ce.explicit_w >= 0.0F && ce.pct_w <= kTableEps) {
                    r_min[ce.row] = std::max(r_min[ce.row], ce.explicit_w);
                }
                r_max[ce.row] = std::max(r_max[ce.row], ce.unpct_max_w);
            }
        }
        float sum_min = 0.0F, sum_max = 0.0F;
        for (size_t r = 0U; r < v_rows; ++r) {
            sum_min += r_min[r];
            sum_max += std::max(r_min[r], r_max[r]);
        }
        const float b_gap = tb_collapsed ? 0.0F : tb.style.border_spacing_y_px * static_cast<float>(v_rows + 1U);
        res.min_content_width = std::max(res.min_content_width, sum_min + b_gap + tbl_chrome);
        res.max_content_width = std::max(res.max_content_width, sum_max + b_gap + tbl_chrome);
        apply_explicit_and_fixed_prefs();
        return res;
    }

    std::vector<TableColumnHint> col_hints;
    std::vector<TableColSpanBorder> col_span_borders;
    collect_table_columns(tree, tree->document, table_box, kZeroPx, col_hints, &col_span_borders);

    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    build_table_topology(tree, tree->document, rows, cells, num_cols, num_rows);
    finalize_table_grid_and_merge_columns(tb_fixed, tb_collapsed, col_hints, cells, num_cols);
    std::vector<float> resolved_cell_h_brd;
    const std::vector<float>* resolved_cell_brd_ptr = nullptr;
    if (tb_collapsed && num_cols > 0U && num_rows > 0U && !cells.empty()) {
        std::vector<CollapsedEdge> intr_h_lat;
        std::vector<CollapsedEdge> intr_v_lat;
        float intr_outer_max[4]{};
        const bool tb_rtl = (tb.style.direction == GRAVITY_DIRECTION_RTL);
        resolve_collapsed_border_grid(tree, table_box, rows, col_span_borders, cells, num_cols,
                                      num_rows, kZeroPx, tb_rtl, intr_h_lat, intr_v_lat,
                                      intr_outer_max, &resolved_cell_h_brd);
        resolved_cell_brd_ptr = &resolved_cell_h_brd;
    }
    const bool tb_min_content_fixed =
        tb_fixed && (tb.style.width.unit == GRAVITY_LEN_MIN_CONTENT);
    populate_table_cell_sizes(tree, tree->styles, opts, tb_collapsed, tb_fixed, kZeroPx, cells,
                              resolved_cell_brd_ptr, tb_min_content_fixed);
    if (num_cols == 0U) return res;

    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    std::vector<float> col_unpct_max(num_cols, 0.0F);
    std::vector<float> col_pct(num_cols, 0.0F);
    std::vector<bool> col_sized(num_cols, false);
    std::vector<float> col_con_max(num_cols, 0.0F);
    for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
        const TableColumnHint& ch = col_hints[c];
        if (ch.min_w > 0.0F) col_min[c] = std::max(col_min[c], ch.min_w);
        if (ch.pct_w > 0.0F) col_pct[c] = std::max(col_pct[c], ch.pct_w);
        if (ch.explicit_w >= 0.0F && ch.pct_w <= 0.0F) {
            col_con_max[c] = std::max(col_con_max[c], ch.explicit_w);
            col_max[c] = std::max(col_max[c], ch.explicit_w);
            col_unpct_max[c] = std::max(col_unpct_max[c], ch.explicit_w);
            col_sized[c] = true;
        }
    }
    const float intr_h_gap =
        tb_collapsed ? 0.0F : tb.style.border_spacing_x_px;
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan == 1U) {
            if (tb_fixed && ce.row == 0U && ce.explicit_w >= 0.0F) {
                col_min[ce.col] = std::max(col_min[ce.col], ce.explicit_w);
                col_max[ce.col] = std::max(col_max[ce.col], ce.explicit_w);
                if (ce.pct_w <= 0.0F) {
                    col_unpct_max[ce.col] = std::max(col_unpct_max[ce.col], ce.explicit_w);
                    col_con_max[ce.col] = std::max(col_con_max[ce.col], ce.explicit_w);
                    col_sized[ce.col] = true;
                }
                if (ce.pct_w > 0.0F) col_pct[ce.col] = std::max(col_pct[ce.col], ce.pct_w);
            } else {
                col_min[ce.col] = std::max(col_min[ce.col], ce.min_w);
                if (ce.explicit_w >= 0.0F && !ce.from_multi_colspan && ce.pct_w <= 0.0F) {
                    col_sized[ce.col] = true;
                    col_con_max[ce.col] = std::max(col_con_max[ce.col], ce.max_w);
                }
                if (ce.pct_w > 0.0F) col_pct[ce.col] = std::max(col_pct[ce.col], ce.pct_w);
                col_max[ce.col] = std::max(col_max[ce.col], ce.max_w);
                col_unpct_max[ce.col] = std::max(col_unpct_max[ce.col], ce.unpct_max_w);
            }
        }
    }
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_sized[c]) {
            col_max[c] = std::max(col_min[c], col_con_max[c]);
            if (col_pct[c] <= 0.0F) col_unpct_max[c] = col_max[c];
        }
    }
    distribute_colspan_intrinsic_widths(cells, col_sized, num_cols, intr_h_gap, col_min, col_max,
                                        col_unpct_max, col_pct);
    float sum_max_cols = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (c < col_hints.size() && std::isfinite(col_hints[c].max_w)) {
            col_max[c] = std::min(col_max[c], std::max(col_min[c], col_hints[c].max_w));
        }
        col_max[c] = std::max(col_min[c], col_max[c]);
        res.min_content_width += col_min[c];
        sum_max_cols += col_max[c];
    }
    bool nested_in_table_cell = false;
    for (GravityBoxId anc = tb.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
         anc = tree->boxes[anc].parent) {
        const BoxRecord& ab = tree->boxes[anc];
        if (ab.kind == GRAVITY_BOX_TABLE_CELL || ab.style.display == GRAVITY_DISPLAY_TABLE_CELL) {
            nested_in_table_cell = true;
            break;
        }
        if (ab.kind == GRAVITY_BOX_TABLE || ab.style.display == GRAVITY_DISPLAY_TABLE ||
            ab.style.display == GRAVITY_DISPLAY_INLINE_TABLE) {
            break;
        }
    }
    const bool suppress_pct_max_expand =
        nested_in_table_cell || (tb.style.width.unit == GRAVITY_LEN_MAX_CONTENT);
    res.max_content_width =
        suppress_pct_max_expand
            ? sum_max_cols
            : compute_pct_expanded_table_width(sum_max_cols, col_pct, col_unpct_max, col_max, 0.0F, false);
    const float h_spacing = (tb.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
                                ? 0.0F
                                : tb.style.border_spacing_x_px * static_cast<float>(num_cols + 1U);
    res.min_content_width += h_spacing + tbl_chrome;
    res.max_content_width += h_spacing + tbl_chrome;
    apply_explicit_and_fixed_prefs();
    return res;
}

void layout_vertical_table_container(GravityLayoutTree* tree,
                                     const GravityStyleTree* styles,
                                     GravityBoxId container,
                                     GravityCssWritingMode tbl_wm,
                                     const std::vector<TableRowEntry>& rows,
                                     const std::vector<GravityBoxId>& captions,
                                     float content_width,
                                     float content_height,
                                     float container_content_height,
                                     bool has_definite_width,
                                     bool has_definite_height,
                                     const GravityLayoutOptions& opts,
                                     size_t depth,
                                     float& out_used_height) {
    (void)captions;
    BoxRecord& tbox = tree->boxes[container];
    const bool collapsed = (tbox.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    if (collapsed) {
        tbox.padding = GravityEdgeSizes{};
        tbox.style.padding = GravityCssEdges{};
    }
    const float inline_gap = collapsed ? kZeroPx : tbox.style.border_spacing_x_px;
    const float block_gap = collapsed ? kZeroPx : tbox.style.border_spacing_y_px;
    const bool tbl_rtl = (tbox.style.direction == GRAVITY_DIRECTION_RTL);
    const bool inline_rev = (tbl_wm == GRAVITY_WM_SIDEWAYS_LR) ? !tbl_rtl : tbl_rtl;
    const bool row_rev = is_vertical_rl_order(tbl_wm);

    /* Extract vertical column hints (<col>/<colgroup> height/min-height/max-height) */
    std::vector<TableColumnHint> col_hints;
    const float h_basis = has_definite_height ? content_height : kZeroPx;
    auto extract_vcol_hint = [&](GravityBoxId box_id) -> TableColumnHint {
        TableColumnHint h{};
        const BoxRecord& cb = tree->boxes[box_id];
        h.collapsed = (cb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
        const bool h_pct = len_contains_pct(cb.style.height);
        if ((cb.style.height.unit == GRAVITY_LEN_PX || cb.style.height.unit == GRAVITY_LEN_PERCENT ||
             cb.style.height.unit == GRAVITY_LEN_CALC) && (!h_pct || h_basis > 0.0F)) {
            const float hv = resolve_box_prop_px(tree, box_id, "height", cb.style.height, h_basis, -1.0F);
            if (hv >= 0.0F) h.explicit_w = hv;
        }
        if ((cb.style.min_height.unit == GRAVITY_LEN_PX || cb.style.min_height.unit == GRAVITY_LEN_CALC) &&
            !len_contains_pct(cb.style.min_height)) {
            h.min_w = std::max(0.0F, resolve_box_prop_px(tree, box_id, "min-height", cb.style.min_height, h_basis, 0.0F));
        }
        if ((cb.style.max_height.unit == GRAVITY_LEN_PX || cb.style.max_height.unit == GRAVITY_LEN_CALC) &&
            !len_contains_pct(cb.style.max_height)) {
            const float mx = resolve_box_prop_px(tree, box_id, "max-height", cb.style.max_height, h_basis,
                                                 std::numeric_limits<float>::infinity());
            if (mx >= 0.0F) h.max_w = mx;
        }
        if (h.explicit_w >= 0.0F) h.explicit_w = std::clamp(h.explicit_w, h.min_w, h.max_w);
        h.has_definite_nonpct_pos = (!h_pct && h.explicit_w > kTableEps);
        return h;
    };
    std::vector<TableColSpanBorder> col_span_borders;
    for (GravityBoxId ch = tbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
            const size_t sp = parse_positive_attr(tree->document, cb.dom_node, "span");
            const size_t c0 = col_hints.size();
            const TableColumnHint h = extract_vcol_hint(ch);
            for (size_t k = 0U; k < sp && col_hints.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                col_hints.push_back(h);
            }
            if (col_hints.size() > c0) {
                col_span_borders.push_back(TableColSpanBorder{c0, col_hints.size() - c0, ch, false});
            }
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            const size_t cg0 = col_hints.size();
            bool had_c = false;
            const TableColumnHint cgh = extract_vcol_hint(ch);
            for (GravityBoxId gc = cb.first_child; gc != GRAVITY_BOX_INVALID; gc = tree->boxes[gc].next_sibling) {
                if (tree->boxes[gc].style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
                    had_c = true;
                    const size_t sp = parse_positive_attr(tree->document, tree->boxes[gc].dom_node, "span");
                    const size_t c0 = col_hints.size();
                    TableColumnHint h = extract_vcol_hint(gc);
                    if (h.explicit_w < 0.0F && cgh.explicit_w >= 0.0F) h.explicit_w = cgh.explicit_w;
                    h.collapsed = h.collapsed || cgh.collapsed;
                    for (size_t k = 0U; k < sp && col_hints.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                        col_hints.push_back(h);
                    }
                    if (col_hints.size() > c0) {
                        col_span_borders.push_back(TableColSpanBorder{c0, col_hints.size() - c0, gc, false});
                    }
                }
            }
            if (!had_c) {
                const size_t sp = parse_positive_attr(tree->document, cb.dom_node, "span");
                for (size_t k = 0U; k < sp && col_hints.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                    col_hints.push_back(cgh);
                }
            }
            if (col_hints.size() > cg0) {
                col_span_borders.push_back(TableColSpanBorder{cg0, col_hints.size() - cg0, ch, true});
            }
        }
    }

    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    build_table_topology(tree, tree->document, rows, cells, num_cols, num_rows);
    size_t keep = num_cols;
    if (!collapsed) {
        for (size_t c = col_hints.size(); c > num_cols; --c) {
            if (col_hints[c - 1U].has_definite_nonpct_pos) {
                keep = c;
                break;
            }
        }
    }
    if (col_hints.size() > keep) col_hints.resize(keep);
    num_cols = std::max(num_cols, col_hints.size());
    if (num_cols == 0U || num_rows == 0U) {
        const float cap_grid_w = has_definite_width ? content_width : kZeroPx;
        const float cap_grid_h = has_definite_height ? content_height : kZeroPx;
        float start_caps_w = 0.0F;
        float end_caps_w = 0.0F;
        for (const GravityBoxId cap : captions) {
            BoxRecord& cap_b = tree->boxes[cap];
            const GravityComputedStyleExt* cap_ex = box_ext(tree, cap);
            const bool is_bot = (cap_ex != nullptr && cap_ex->caption_side_bottom);
            const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_grid_h);
            const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
            const bool cap_auto_w =
                (cap_b.style.width.unit == GRAVITY_LEN_AUTO || cap_b.style.width.unit == GRAVITY_LEN_NONE);
            const float cw_arg = cap_auto_w ? ci.max_content_width : cap_grid_w;
            layout_box_node(tree, styles, cap, cw_arg, cap_grid_h, !cap_auto_w, opts, depth + 1U);
            const float mt_px = (cap_b.style.margin.top.unit == GRAVITY_LEN_AUTO &&
                                 cap_b.style.margin.bottom.unit == GRAVITY_LEN_AUTO)
                                    ? std::max(0.0F, (cap_grid_h - cap_b.border_box.height) * 0.5F)
                                    : cm.top;
            const float mb_px = (cap_b.style.margin.top.unit == GRAVITY_LEN_AUTO &&
                                 cap_b.style.margin.bottom.unit == GRAVITY_LEN_AUTO)
                                    ? std::max(0.0F, (cap_grid_h - cap_b.border_box.height) * 0.5F)
                                    : cm.bottom;
            cap_b.margin = GravityEdgeSizes{mt_px, cm.right, mb_px, cm.left};
            const float tot_w = cap_b.border_box.width + cm.left + cm.right;
            if (is_bot) end_caps_w += tot_w;
            else start_caps_w += tot_w;
        }
        tree->boxes[container].content_box.width = std::max(cap_grid_w, start_caps_w + end_caps_w);
        out_used_height = cap_grid_h;
        return;
    }

    /* Resolve CSS 2.2 §17.6.2 collapsing border lattice on physical grid (vr, vc) */
    struct VCollapsedEdge {
        GravityCssBorderStyle style = GRAVITY_BORDER_NONE;
        float width = 0.0F;
        GravityCssColor color{};
        uint8_t origin_prio = 0U;
    };
    auto floor_cmp_w = [](float w) noexcept -> float {
        return (w >= 1.0F) ? std::floor(w + kTableEps) : w;
    };
    auto style_rank = [](GravityCssBorderStyle st) noexcept -> int {
        switch (st) {
            case GRAVITY_BORDER_DOUBLE: return 8;
            case GRAVITY_BORDER_SOLID: return 7;
            case GRAVITY_BORDER_DASHED: return 6;
            case GRAVITY_BORDER_DOTTED: return 5;
            case GRAVITY_BORDER_RIDGE: return 4;
            case GRAVITY_BORDER_OUTSET: return 3;
            case GRAVITY_BORDER_GROOVE: return 2;
            case GRAVITY_BORDER_INSET: return 1;
            default: return 0;
        }
    };
    auto resolve_win = [&](VCollapsedEdge a, VCollapsedEdge b) noexcept -> VCollapsedEdge {
        if (a.style == GRAVITY_BORDER_HIDDEN || b.style == GRAVITY_BORDER_HIDDEN) {
            return VCollapsedEdge{GRAVITY_BORDER_HIDDEN, 0.0F, {}, 5U};
        }
        if (a.style == GRAVITY_BORDER_NONE) return b;
        if (b.style == GRAVITY_BORDER_NONE) return a;
        const float aw = floor_cmp_w(a.width), bw = floor_cmp_w(b.width);
        if (aw > bw + kTableEps) return a;
        if (bw > aw + kTableEps) return b;
        const int ra = style_rank(a.style), rb = style_rank(b.style);
        if (ra != rb) return (ra > rb) ? a : b;
        return (a.origin_prio >= b.origin_prio) ? a : b;
    };
    auto make_e = [&](const BoxRecord& br, size_t side, const GravityEdgeSizes& ew,
                      uint8_t prio) noexcept -> VCollapsedEdge {
        const float raw_w =
            (side == 0U) ? ew.top : ((side == 1U) ? ew.right : ((side == 2U) ? ew.bottom : ew.left));
        const GravityCssColor col =
            (side == 0U) ? br.style.border_top_color
                         : ((side == 1U) ? br.style.border_right_color
                                         : ((side == 2U) ? br.style.border_bottom_color
                                                         : br.style.border_left_color));
        const GravityCssBorderStyle st = br.style.border_style[side];
        return VCollapsedEdge{st, (st == GRAVITY_BORDER_NONE || st == GRAVITY_BORDER_HIDDEN) ? 0.0F : floor_cmp_w(raw_w), col, prio};
    };

    std::vector<VCollapsedEdge> phys_h; /* vertical-axis col dividers: (num_cols + 1) x num_rows */
    std::vector<VCollapsedEdge> phys_v; /* horizontal-axis row dividers: num_cols x (num_rows + 1) */
    const bool build_lat = (collapsed && !cells.empty());
    if (build_lat) {
        constexpr size_t kBT = 0U, kBR = 1U, kBB = 2U, kBL = 3U;
        phys_h.assign((num_cols + 1U) * num_rows, VCollapsedEdge{});
        phys_v.assign(num_cols * (num_rows + 1U), VCollapsedEdge{});
        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            const TableCellEntry& ce = cells[ci];
            const BoxRecord& cb = tree->boxes[ce.box];
            const GravityEdgeSizes bw = resolve_edges_px(cb.style.border_width, content_width);
            const size_t vc0 = inline_rev ? (num_cols - (ce.col + ce.colspan)) : ce.col;
            const size_t vc1 = vc0 + ce.colspan;
            const size_t vr0 = row_rev ? (num_rows - (ce.row + ce.rowspan)) : ce.row;
            const size_t vr1 = vr0 + ce.rowspan;
            const VCollapsedEdge et = make_e(cb, kBT, bw, 5U), eb = make_e(cb, kBB, bw, 5U);
            const VCollapsedEdge el = make_e(cb, kBL, bw, 5U), er = make_e(cb, kBR, bw, 5U);
            for (size_t vr = vr0; vr < vr1 && vr < num_rows; ++vr) {
                phys_h[vc0 * num_rows + vr] = resolve_win(phys_h[vc0 * num_rows + vr], et);
                phys_h[vc1 * num_rows + vr] = resolve_win(phys_h[vc1 * num_rows + vr], eb);
            }
            for (size_t vc = vc0; vc < vc1 && vc < num_cols; ++vc) {
                phys_v[vc * (num_rows + 1U) + vr0] = resolve_win(phys_v[vc * (num_rows + 1U) + vr0], el);
                phys_v[vc * (num_rows + 1U) + vr1] = resolve_win(phys_v[vc * (num_rows + 1U) + vr1], er);
            }
        }
        const BoxRecord& tr_b = tree->boxes[container];
        const GravityEdgeSizes tbw = resolve_edges_px(tr_b.style.border_width, content_width);
        const VCollapsedEdge tt = make_e(tr_b, kBT, tbw, 0U), tb = make_e(tr_b, kBB, tbw, 0U);
        const VCollapsedEdge tl = make_e(tr_b, kBL, tbw, 0U), tr = make_e(tr_b, kBR, tbw, 0U);
        for (size_t vr = 0U; vr < num_rows; ++vr) {
            phys_h[vr] = resolve_win(phys_h[vr], tt);
            phys_h[num_cols * num_rows + vr] = resolve_win(phys_h[num_cols * num_rows + vr], tb);
        }
        for (size_t vc = 0U; vc < num_cols; ++vc) {
            phys_v[vc * (num_rows + 1U)] = resolve_win(phys_v[vc * (num_rows + 1U)], tl);
            phys_v[vc * (num_rows + 1U) + num_rows] = resolve_win(phys_v[vc * (num_rows + 1U) + num_rows], tr);
        }
        for (size_t r = 0U; r < rows.size() && r < num_rows; ++r) {
            const size_t vr = row_rev ? (num_rows - 1U - r) : r;
            if (rows[r].row_box != GRAVITY_BOX_INVALID) {
                const BoxRecord& rbx = tree->boxes[rows[r].row_box];
                const GravityEdgeSizes rbw = resolve_edges_px(rbx.style.border_width, content_width);
                const VCollapsedEdge rt = make_e(rbx, kBT, rbw, 4U), rb = make_e(rbx, kBB, rbw, 4U);
                const VCollapsedEdge rl = make_e(rbx, kBL, rbw, 4U), rr = make_e(rbx, kBR, rbw, 4U);
                phys_h[vr] = resolve_win(phys_h[vr], rt);
                phys_h[num_cols * num_rows + vr] = resolve_win(phys_h[num_cols * num_rows + vr], rb);
                for (size_t vc = 0U; vc < num_cols; ++vc) {
                    phys_v[vc * (num_rows + 1U) + vr] = resolve_win(phys_v[vc * (num_rows + 1U) + vr], rl);
                    phys_v[vc * (num_rows + 1U) + vr + 1U] = resolve_win(phys_v[vc * (num_rows + 1U) + vr + 1U], rr);
                }
            }
            if (rows[r].rowgroup_box != GRAVITY_BOX_INVALID) {
                const BoxRecord& rgb = tree->boxes[rows[r].rowgroup_box];
                const GravityEdgeSizes gbw = resolve_edges_px(rgb.style.border_width, content_width);
                const VCollapsedEdge gt = make_e(rgb, kBT, gbw, 3U), gb = make_e(rgb, kBB, gbw, 3U);
                phys_h[vr] = resolve_win(phys_h[vr], gt);
                phys_h[num_cols * num_rows + vr] = resolve_win(phys_h[num_cols * num_rows + vr], gb);
                const bool grp_start = (r == 0U || rows[r - 1U].group_id != rows[r].group_id);
                const bool grp_end = (r + 1U >= rows.size() || rows[r + 1U].group_id != rows[r].group_id);
                if (grp_start) {
                    const size_t phys_b = row_rev ? (vr + 1U) : vr;
                    const size_t side = row_rev ? kBR : kBL;
                    const VCollapsedEdge ge = make_e(rgb, side, gbw, 3U);
                    for (size_t vc = 0U; vc < num_cols; ++vc) {
                        phys_v[vc * (num_rows + 1U) + phys_b] = resolve_win(phys_v[vc * (num_rows + 1U) + phys_b], ge);
                    }
                }
                if (grp_end) {
                    const size_t phys_b = row_rev ? vr : (vr + 1U);
                    const size_t side = row_rev ? kBL : kBR;
                    const VCollapsedEdge ge = make_e(rgb, side, gbw, 3U);
                    for (size_t vc = 0U; vc < num_cols; ++vc) {
                        phys_v[vc * (num_rows + 1U) + phys_b] = resolve_win(phys_v[vc * (num_rows + 1U) + phys_b], ge);
                    }
                }
            }
        }
        for (const TableColSpanBorder& csb : col_span_borders) {
            const size_t c0 = csb.col_start;
            const size_t c1 = std::min(num_cols, csb.col_start + csb.col_span);
            if (c0 >= c1) continue;
            const size_t vc0 = inline_rev ? (num_cols - c1) : c0;
            const size_t vc1 = inline_rev ? (num_cols - c0) : c1;
            const BoxRecord& cbx = tree->boxes[csb.box_id];
            const GravityEdgeSizes cbw = resolve_edges_px(cbx.style.border_width, content_width);
            const uint8_t pr = csb.is_colgroup ? 1U : 2U;
            const VCollapsedEdge ct = make_e(cbx, kBT, cbw, pr), cb = make_e(cbx, kBB, cbw, pr);
            const VCollapsedEdge cl = make_e(cbx, kBL, cbw, pr), cr = make_e(cbx, kBR, cbw, pr);
            for (size_t vr = 0U; vr < num_rows; ++vr) {
                phys_h[vc0 * num_rows + vr] = resolve_win(phys_h[vc0 * num_rows + vr], ct);
                phys_h[vc1 * num_rows + vr] = resolve_win(phys_h[vc1 * num_rows + vr], cb);
            }
            for (size_t vc = vc0; vc < vc1 && vc < num_cols; ++vc) {
                phys_v[vc * (num_rows + 1U)] = resolve_win(phys_v[vc * (num_rows + 1U)], cl);
                phys_v[vc * (num_rows + 1U) + num_rows] = resolve_win(phys_v[vc * (num_rows + 1U) + num_rows], cr);
            }
        }
        BoxRecord& mut_t = tree->boxes[container];
        const GravityEdgeSizes old_b = mut_t.border;
        VCollapsedEdge om[4]{};
        for (size_t vr = 0U; vr < num_rows; ++vr) {
            om[kBT] = resolve_win(om[kBT], phys_h[vr]);
            om[kBB] = resolve_win(om[kBB], phys_h[num_cols * num_rows + vr]);
        }
        for (size_t vc = 0U; vc < num_cols; ++vc) {
            om[kBL] = resolve_win(om[kBL], phys_v[vc * (num_rows + 1U)]);
            om[kBR] = resolve_win(om[kBR], phys_v[vc * (num_rows + 1U) + num_rows]);
        }
        auto set_half_b = [](const VCollapsedEdge& e, GravityCssLength& l, GravityCssBorderStyle& s, float& px) {
            if (e.style == GRAVITY_BORDER_HIDDEN || e.style == GRAVITY_BORDER_NONE || e.width <= kTableEps) {
                px = 0.0F;
                l = GravityCssLength{GRAVITY_LEN_PX, 0.0F, kZeroPx};
                s = GRAVITY_BORDER_NONE;
            } else {
                px = e.width * kHalfBorder;
                l = GravityCssLength{GRAVITY_LEN_PX, px, kZeroPx};
                s = e.style;
            }
        };
        set_half_b(om[kBT], mut_t.style.border_width.top, mut_t.style.border_style[kBT], mut_t.border.top);
        set_half_b(om[kBR], mut_t.style.border_width.right, mut_t.style.border_style[kBR], mut_t.border.right);
        set_half_b(om[kBB], mut_t.style.border_width.bottom, mut_t.style.border_style[kBB], mut_t.border.bottom);
        set_half_b(om[kBL], mut_t.style.border_width.left, mut_t.style.border_style[kBL], mut_t.border.left);
        mut_t.content_box.x += (mut_t.border.left - old_b.left);
        mut_t.content_box.y += (mut_t.border.top - old_b.top);

        for (const TableCellEntry& ce : cells) {
            BoxRecord& cb = tree->boxes[ce.box];
            cb.style.margin = {};
            const size_t vc0 = inline_rev ? (num_cols - (ce.col + ce.colspan)) : ce.col;
            const size_t vc1 = vc0 + ce.colspan;
            const size_t vr0 = row_rev ? (num_rows - (ce.row + ce.rowspan)) : ce.row;
            const size_t vr1 = vr0 + ce.rowspan;
            VCollapsedEdge et{}, eb{}, el{}, er{};
            for (size_t vr = vr0; vr < vr1 && vr < num_rows; ++vr) {
                et = resolve_win(et, phys_h[vc0 * num_rows + vr]);
                eb = resolve_win(eb, phys_h[vc1 * num_rows + vr]);
            }
            for (size_t vc = vc0; vc < vc1 && vc < num_cols; ++vc) {
                el = resolve_win(el, phys_v[vc * (num_rows + 1U) + vr0]);
                er = resolve_win(er, phys_v[vc * (num_rows + 1U) + vr1]);
            }
            auto set_ch = [](const VCollapsedEdge& e, GravityCssLength& lw, GravityCssBorderStyle& ls, GravityCssColor& lc) {
                const float hw = (e.style == GRAVITY_BORDER_HIDDEN || e.style == GRAVITY_BORDER_NONE) ? 0.0F : (e.width * kHalfBorder);
                lw = GravityCssLength{GRAVITY_LEN_PX, hw, kZeroPx};
                ls = (hw > kTableEps) ? e.style : GRAVITY_BORDER_NONE;
                lc = e.color;
            };
            set_ch(et, cb.style.border_width.top, cb.style.border_style[0], cb.style.border_top_color);
            set_ch(er, cb.style.border_width.right, cb.style.border_style[1], cb.style.border_right_color);
            set_ch(eb, cb.style.border_width.bottom, cb.style.border_style[2], cb.style.border_bottom_color);
            set_ch(el, cb.style.border_width.left, cb.style.border_style[3], cb.style.border_left_color);
        }
    }

    /* 1. Compute vertical column heights (along inline Y axis) */
    std::vector<float> col_heights(num_cols, 0.0F);
    std::vector<float> col_min_heights(num_cols, 0.0F);
    for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
        if (col_hints[c].collapsed) continue;
        if (col_hints[c].explicit_w >= 0.0F) col_heights[c] = std::max(col_heights[c], col_hints[c].explicit_w);
        if (col_hints[c].min_w > 0.0F) {
            col_heights[c] = std::max(col_heights[c], col_hints[c].min_w);
            col_min_heights[c] = std::max(col_min_heights[c], col_hints[c].min_w);
        }
    }
    const bool table_has_inline_cap =
        has_definite_height ||
        (tbox.style.max_height.unit != GRAVITY_LEN_NONE && tbox.style.max_height.unit != GRAVITY_LEN_AUTO);
    std::vector<float> cell_min_h(cells.size(), kZeroPx);
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        BoxRecord& cb = tree->boxes[ce.box];
        const GravityCssLength saved_w = cb.style.width;
        const GravityCssLength saved_h = cb.style.height;
        const GravityCssBoxSizing saved_bs = cb.style.box_sizing;
        const GravityComputedStyleExt* ce_ex = box_ext(tree, ce.box);
        const bool cell_is_vert = (ce_ex != nullptr && is_vertical_writing_mode(ce_ex->writing_mode));
        const bool cell_has_pct_w1 =
            (cb.style.width.unit == GRAVITY_LEN_PERCENT ||
             (cb.style.width.unit == GRAVITY_LEN_CALC && std::fabs(cb.style.width.percent) > kTableEps));
        const bool cell_has_def_w1 =
            (cb.style.width.unit != GRAVITY_LEN_AUTO && cb.style.width.unit != GRAVITY_LEN_NONE) &&
            (!cell_has_pct_w1 || has_definite_width);
        const float cell_avail_w1 = cell_has_pct_w1 ? content_width : kZeroPx;
        float min_ch_need = kZeroPx;
        bool has_vert_min_probe = false;
        if (table_has_inline_cap && cell_is_vert) {
            /* CSS Tables 3 §4.1 / CSS Writing Modes 3 §7.1: measure the vertical cell's min-content
             * inline-size (physical height) by probing with a zero inline content budget so breakable
             * vertical runs wrap to their longest unbreakable inline segment. */
            cb.style.height = GravityCssLength{GRAVITY_LEN_PX, kZeroPx, kZeroPx};
            cb.style.box_sizing = GRAVITY_BOX_SIZING_CONTENT_BOX;
            cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
            layout_box_node(tree, styles, ce.box, cell_avail_w1, kZeroPx, cell_has_def_w1, opts, depth + 1U);
            const BoxRecord& pcb = tree->boxes[ce.box];
            const float probe_v_chrome =
                pcb.padding.top + pcb.padding.bottom + pcb.border.top + pcb.border.bottom;
            float min_cy = std::numeric_limits<float>::infinity();
            float max_cy = -std::numeric_limits<float>::infinity();
            float max_child_h = kZeroPx;
            for (GravityBoxId ch = pcb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& chb = tree->boxes[ch];
                if (is_out_of_flow(chb)) continue;
                const float ch_top = chb.border_box.y - chb.margin.top;
                const float ch_bot = chb.border_box.y + chb.border_box.height + chb.margin.bottom;
                min_cy = std::min(min_cy, ch_top);
                max_cy = std::max(max_cy, ch_bot);
                max_child_h = std::max(max_child_h,
                                       chb.border_box.height + chb.margin.top + chb.margin.bottom);
            }
            const float span_cy =
                (std::isfinite(min_cy) && std::isfinite(max_cy) && max_cy > min_cy)
                    ? (max_cy - min_cy)
                    : kZeroPx;
            min_ch_need = std::max(max_child_h, span_cy) + probe_v_chrome;
            if ((pcb.style.min_height.unit == GRAVITY_LEN_PX ||
                 (pcb.style.min_height.unit == GRAVITY_LEN_CALC && !len_contains_pct(pcb.style.min_height)))) {
                float minh = resolve_box_prop_px(tree, ce.box, "min-height", pcb.style.min_height, h_basis, kZeroPx);
                if (saved_bs == GRAVITY_BOX_SIZING_CONTENT_BOX) minh += probe_v_chrome;
                min_ch_need = std::max(min_ch_need, minh);
            }
            has_vert_min_probe = true;
            tree->boxes[ce.box].style.height = saved_h;
            tree->boxes[ce.box].style.box_sizing = saved_bs;
        } else if (has_definite_height &&
                   cb.style.height.unit != GRAVITY_LEN_AUTO && cb.style.height.unit != GRAVITY_LEN_NONE) {
            cb.style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, kZeroPx};
            cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
            layout_box_node(tree, styles, ce.box, cell_avail_w1, 0.0F, cell_has_def_w1, opts, depth + 1U);
            min_ch_need = tree->boxes[ce.box].border_box.height;
            tree->boxes[ce.box].style.height = saved_h;
        }
        tree->boxes[ce.box].content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
        layout_box_node(tree, styles, ce.box, content_width, has_definite_height ? content_height : 0.0F,
                        has_definite_width, opts, depth + 1U);
        float ch_need = tree->boxes[ce.box].border_box.height;
        const float c_v_pad_brd = tree->boxes[ce.box].padding.top + tree->boxes[ce.box].padding.bottom +
                                  tree->boxes[ce.box].border.top + tree->boxes[ce.box].border.bottom;
        if (tree->boxes[ce.box].style.height.unit == GRAVITY_LEN_PX ||
            tree->boxes[ce.box].style.height.unit == GRAVITY_LEN_CALC) {
            float eh = resolve_box_prop_px(tree, ce.box, "height", tree->boxes[ce.box].style.height, h_basis, 0.0F);
            if (tree->boxes[ce.box].style.box_sizing == GRAVITY_BOX_SIZING_CONTENT_BOX) eh += c_v_pad_brd;
            ch_need = std::max(ch_need, eh);
        }
        if (has_vert_min_probe) {
            min_ch_need = std::min(ch_need, std::max(min_ch_need, c_v_pad_brd));
        } else {
            if (min_ch_need <= kTableEps) min_ch_need = ch_need;
            if (tree->boxes[ce.box].style.height.unit != GRAVITY_LEN_PX &&
                tree->boxes[ce.box].style.height.unit != GRAVITY_LEN_CALC) {
                min_ch_need = std::max(min_ch_need, ch_need);
            }
        }
        tree->boxes[ce.box].style.width = saved_w;
        tree->boxes[ce.box].style.height = saved_h;
        tree->boxes[ce.box].style.box_sizing = saved_bs;
        cell_min_h[ci] = std::min(ch_need, min_ch_need);
        if (ce.colspan == 1U && ce.col < num_cols && !(ce.col < col_hints.size() && col_hints[ce.col].collapsed)) {
            col_heights[ce.col] = std::max(col_heights[ce.col], ch_need);
            col_min_heights[ce.col] = std::max(col_min_heights[ce.col], cell_min_h[ci]);
        }
    }
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        if (ce.colspan <= 1U) continue;
        float sp_h = inline_gap * static_cast<float>(ce.colspan - 1U);
        float sp_min_h = inline_gap * static_cast<float>(ce.colspan - 1U);
        size_t vis = 0U;
        for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
            if (c >= col_hints.size() || !col_hints[c].collapsed) {
                sp_h += col_heights[c];
                sp_min_h += col_min_heights[c];
                ++vis;
            }
        }
        const float need = tree->boxes[ce.box].border_box.height;
        if (vis > 0U && need > sp_h + kTableEps) {
            const float add = (need - sp_h) / static_cast<float>(vis);
            for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
                if (c >= col_hints.size() || !col_hints[c].collapsed) col_heights[c] += add;
            }
        }
        const float min_need = cell_min_h[ci];
        if (vis > 0U && min_need > sp_min_h + kTableEps) {
            const float add_min = (min_need - sp_min_h) / static_cast<float>(vis);
            for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
                if (c >= col_hints.size() || !col_hints[c].collapsed) {
                    col_min_heights[c] += add_min;
                    col_heights[c] = std::max(col_heights[c], col_min_heights[c]);
                }
            }
        }
    }
    size_t vis_col_cnt = 0U;
    float total_cols_h = kZeroPx;
    float total_min_cols_h = kZeroPx;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (c < col_hints.size() && col_hints[c].collapsed) {
            col_heights[c] = kZeroPx;
            col_min_heights[c] = kZeroPx;
        } else {
            ++vis_col_cnt;
            total_cols_h += col_heights[c];
            total_min_cols_h += col_min_heights[c];
        }
    }
    const float v_spacing_tot = (vis_col_cnt > 0U) ? (inline_gap * static_cast<float>(vis_col_cnt + 1U)) : kZeroPx;
    float grid_h = total_cols_h + v_spacing_tot;
    const float target_base_h = has_definite_height ? content_height : grid_h;
    const float clamped_grid_h = clamp_dimension_box(
        tree, container, false, target_base_h,
        tbox.style.min_height, tbox.style.max_height, container_content_height, nullptr);
    if (clamped_grid_h > grid_h + kTableEps && vis_col_cnt > 0U) {
        const float scale = (total_cols_h > kTableEps) ? ((clamped_grid_h - v_spacing_tot) / total_cols_h) : 1.0F;
        if (total_cols_h > kTableEps) {
            for (float& ch : col_heights) ch *= scale;
        } else {
            const float eq = (clamped_grid_h - v_spacing_tot) / static_cast<float>(vis_col_cnt);
            for (size_t c = 0U; c < num_cols; ++c) {
                if (c >= col_hints.size() || !col_hints[c].collapsed) col_heights[c] = eq;
            }
        }
        grid_h = clamped_grid_h;
    } else if (table_has_inline_cap && clamped_grid_h + kTableEps < grid_h && vis_col_cnt > 0U) {
        const float target_cols_h = std::max(total_min_cols_h, clamped_grid_h - v_spacing_tot);
        const float room = total_cols_h - total_min_cols_h;
        if (target_cols_h + kTableEps < total_cols_h && room > kTableEps) {
            const float ratio = std::max(0.0F, (target_cols_h - total_min_cols_h) / room);
            for (size_t c = 0U; c < num_cols; ++c) {
                if (c >= col_hints.size() || !col_hints[c].collapsed) {
                    col_heights[c] = col_min_heights[c] + (col_heights[c] - col_min_heights[c]) * ratio;
                }
            }
            grid_h = target_cols_h + v_spacing_tot;
        }
    }

    /* 2. Pass-1 cells constrained to column height -> determine row block widths */
    std::vector<float> row_widths(num_rows, kZeroPx);
    std::vector<bool> row_collapsed(num_rows, false);
    for (size_t r = 0U; r < rows.size() && r < num_rows; ++r) {
        if (rows[r].row_box != GRAVITY_BOX_INVALID) {
            const BoxRecord& rb = tree->boxes[rows[r].row_box];
            if (rb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE) row_collapsed[r] = true;
            if (!row_collapsed[r] &&
                (rb.style.width.unit == GRAVITY_LEN_PX || rb.style.width.unit == GRAVITY_LEN_CALC)) {
                row_widths[r] = std::max(row_widths[r],
                                         resolve_box_prop_px(tree, rows[r].row_box, "width", rb.style.width, content_width, 0.0F));
            }
        }
    }
    std::vector<float> cell_span_h(cells.size(), kZeroPx);
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        float sp_h = 0.0F;
        size_t vis_c = 0U;
        for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
            if (c >= col_hints.size() || !col_hints[c].collapsed) {
                sp_h += col_heights[c];
                ++vis_c;
            }
        }
        if (vis_c > 1U) sp_h += inline_gap * static_cast<float>(vis_c - 1U);
        cell_span_h[ci] = sp_h;
        BoxRecord& cb = tree->boxes[ce.box];
        const GravityCssLength sv_h = cb.style.height;
        const GravityCssBoxSizing sv_bs = cb.style.box_sizing;
        const float vc = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
        const float p1_h = (sv_bs == GRAVITY_BOX_SIZING_BORDER_BOX) ? sp_h : std::max(0.0F, sp_h - vc);
        cb.style.height = GravityCssLength{GRAVITY_LEN_PX, p1_h, kZeroPx};
        cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
        const bool cell_has_pct_w =
            (cb.style.width.unit == GRAVITY_LEN_PERCENT ||
             (cb.style.width.unit == GRAVITY_LEN_CALC && std::fabs(cb.style.width.percent) > kTableEps));
        const bool cell_has_def_w =
            (cb.style.width.unit != GRAVITY_LEN_AUTO && cb.style.width.unit != GRAVITY_LEN_NONE) &&
            (!cell_has_pct_w || has_definite_width);
        const float cell_avail_w = cell_has_pct_w ? content_width : kZeroPx;
        layout_box_node(tree, styles, ce.box, cell_avail_w, sp_h, cell_has_def_w, opts, depth + 1U);
        /* CSS Tables 3 §3.10: a table cell's specified block-size acts as a minimum size;
         * in vertical writing modes, expand the cell's physical width to fit in-flow content. */
        if (cell_has_def_w) {
            BoxRecord& mut_cb = tree->boxes[ce.box];
            float max_child_blk = kZeroPx;
            for (GravityBoxId ch = mut_cb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& chb = tree->boxes[ch];
                if (is_out_of_flow(chb) || chb.border_box.width <= kTableEps) continue;
                const float ext_w = row_rev
                    ? ((mut_cb.content_box.x + mut_cb.content_box.width) -
                       (chb.border_box.x - chb.margin.left))
                    : ((chb.border_box.x + chb.border_box.width + chb.margin.right) -
                       mut_cb.content_box.x);
                max_child_blk = std::max(max_child_blk, ext_w);
            }
            if (max_child_blk > mut_cb.content_box.width + kTableEps) {
                const float delta_w = max_child_blk - mut_cb.content_box.width;
                mut_cb.content_box.width = max_child_blk;
                update_border_box_from_content(mut_cb);
                if (row_rev) {
                    for (GravityBoxId ch = mut_cb.first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        if (!is_out_of_flow(tree->boxes[ch])) {
                            shift_box_subtree(tree, ch, delta_w, kZeroPx);
                        }
                    }
                }
            }
        }
        tree->boxes[ce.box].style.height = sv_h;
        tree->boxes[ce.box].style.box_sizing = sv_bs;
        if (ce.rowspan == 1U && !row_collapsed[ce.row]) {
            row_widths[ce.row] = std::max(row_widths[ce.row], tree->boxes[ce.box].border_box.width);
        }
    }
    size_t vis_row_cnt = 0U;
    float total_rows_w = kZeroPx;
    for (size_t r = 0U; r < num_rows; ++r) {
        if (row_collapsed[r]) row_widths[r] = kZeroPx;
        else {
            ++vis_row_cnt;
            total_rows_w += row_widths[r];
        }
    }
    const float h_spacing_tot = (vis_row_cnt > 0U) ? (block_gap * static_cast<float>(vis_row_cnt + 1U)) : kZeroPx;
    float grid_w = total_rows_w + h_spacing_tot;
    const float target_tbl_w = has_definite_width ? std::max(grid_w, content_width) : grid_w;
    const float clamped_w = clamp_dimension_box(tree, container, true, target_tbl_w, tbox.style.min_width,
                                                tbox.style.max_width, content_width, nullptr);
    if (clamped_w > grid_w + kTableEps && vis_row_cnt > 0U) {
        const float extra = (clamped_w - grid_w) / static_cast<float>(vis_row_cnt);
        for (size_t r = 0U; r < num_rows; ++r) {
            if (!row_collapsed[r]) row_widths[r] += extra;
        }
        grid_w = clamped_w;
    }

    std::vector<GravityBoxId> start_caps;
    std::vector<GravityBoxId> end_caps;
    for (const GravityBoxId cap : captions) {
        const GravityComputedStyleExt* cap_ex = box_ext(tree, cap);
        if (cap_ex != nullptr && cap_ex->caption_side_bottom) end_caps.push_back(cap);
        else start_caps.push_back(cap);
    }
    const float cap_avail_h =
        grid_h + tree->boxes[container].padding.top + tree->boxes[container].padding.bottom +
        tree->boxes[container].border.top + tree->boxes[container].border.bottom;
    const float cap_outer_top_y =
        tree->boxes[container].content_box.y - tree->boxes[container].padding.top -
        tree->boxes[container].border.top;
    const float tbl_outer_x0 =
        tree->boxes[container].content_box.x - tree->boxes[container].padding.left -
        tree->boxes[container].border.left;
    float start_caps_w = 0.0F;
    float end_caps_w = 0.0F;
    if (!start_caps.empty() || !end_caps.empty()) {
        for (const GravityBoxId cap : start_caps) {
            BoxRecord& cap_b = tree->boxes[cap];
            const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_h);
            const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
            const bool cap_auto_w =
                (cap_b.style.width.unit == GRAVITY_LEN_AUTO || cap_b.style.width.unit == GRAVITY_LEN_NONE);
            const float cw_arg = cap_auto_w ? ci.max_content_width : grid_w;
            layout_box_node(tree, styles, cap, cw_arg, cap_avail_h, !cap_auto_w, opts, depth + 1U);
            const float mt_px = (cap_b.style.margin.top.unit == GRAVITY_LEN_AUTO &&
                                 cap_b.style.margin.bottom.unit == GRAVITY_LEN_AUTO)
                                    ? std::max(0.0F, (cap_avail_h - cap_b.border_box.height) * 0.5F)
                                    : cm.top;
            const float mb_px = (cap_b.style.margin.top.unit == GRAVITY_LEN_AUTO &&
                                 cap_b.style.margin.bottom.unit == GRAVITY_LEN_AUTO)
                                    ? std::max(0.0F, (cap_avail_h - cap_b.border_box.height) * 0.5F)
                                    : cm.bottom;
            cap_b.margin = GravityEdgeSizes{mt_px, cm.right, mb_px, cm.left};
            start_caps_w += tree->boxes[cap].border_box.width + cm.left + cm.right;
        }
        for (const GravityBoxId cap : end_caps) {
            BoxRecord& cap_b = tree->boxes[cap];
            const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_h);
            const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
            const bool cap_auto_w =
                (cap_b.style.width.unit == GRAVITY_LEN_AUTO || cap_b.style.width.unit == GRAVITY_LEN_NONE);
            const float cw_arg = cap_auto_w ? ci.max_content_width : grid_w;
            layout_box_node(tree, styles, cap, cw_arg, cap_avail_h, !cap_auto_w, opts, depth + 1U);
            const float mt_px = (cap_b.style.margin.top.unit == GRAVITY_LEN_AUTO &&
                                 cap_b.style.margin.bottom.unit == GRAVITY_LEN_AUTO)
                                    ? std::max(0.0F, (cap_avail_h - cap_b.border_box.height) * 0.5F)
                                    : cm.top;
            const float mb_px = (cap_b.style.margin.top.unit == GRAVITY_LEN_AUTO &&
                                 cap_b.style.margin.bottom.unit == GRAVITY_LEN_AUTO)
                                    ? std::max(0.0F, (cap_avail_h - cap_b.border_box.height) * 0.5F)
                                    : cm.bottom;
            cap_b.margin = GravityEdgeSizes{mt_px, cm.right, mb_px, cm.left};
            end_caps_w += tree->boxes[cap].border_box.width + cm.left + cm.right;
        }
    }
    const float total_tbl_w = start_caps_w + grid_w + end_caps_w;
    tree->boxes[container].content_box.width = total_tbl_w;
    if (!start_caps.empty() || !end_caps.empty()) {
        float cur_sx = row_rev ? (tbl_outer_x0 + total_tbl_w + tree->boxes[container].padding.left +
                                  tree->boxes[container].border.left +
                                  tree->boxes[container].padding.right +
                                  tree->boxes[container].border.right)
                               : tbl_outer_x0;
        for (const GravityBoxId cap : start_caps) {
            BoxRecord& cap_b = tree->boxes[cap];
            const GravityEdgeSizes cm = cap_b.margin;
            const float target_x = row_rev
                                       ? (cur_sx - cm.right - cap_b.border_box.width + cap_b.padding.left +
                                          cap_b.border.left)
                                       : (cur_sx + cm.left + cap_b.padding.left + cap_b.border.left);
            const float target_y = cap_outer_top_y + cm.top + cap_b.padding.top + cap_b.border.top;
            shift_box_subtree(tree, cap, target_x - cap_b.content_box.x, target_y - cap_b.content_box.y);
            if (row_rev) cur_sx -= (cap_b.border_box.width + cm.left + cm.right);
            else cur_sx += (cap_b.border_box.width + cm.left + cm.right);
        }
        float cur_ex = row_rev ? tbl_outer_x0
                               : (tbl_outer_x0 + start_caps_w + grid_w +
                                  tree->boxes[container].padding.left + tree->boxes[container].border.left +
                                  tree->boxes[container].padding.right + tree->boxes[container].border.right);
        for (const GravityBoxId cap : end_caps) {
            BoxRecord& cap_b = tree->boxes[cap];
            const GravityEdgeSizes cm = cap_b.margin;
            const float target_x = row_rev
                                       ? (cur_ex + cm.left + cap_b.padding.left + cap_b.border.left)
                                       : (cur_ex + cm.left + cap_b.padding.left + cap_b.border.left);
            const float target_y = cap_outer_top_y + cm.top + cap_b.padding.top + cap_b.border.top;
            shift_box_subtree(tree, cap, target_x - cap_b.content_box.x, target_y - cap_b.content_box.y);
            cur_ex += (cap_b.border_box.width + cm.left + cm.right);
        }
    }

    /* 3. Compute physical col_y (top->bot or bot->top) and row_x (left->right or right->left) */
    const float origin_x =
        tree->boxes[container].content_box.x + (row_rev ? end_caps_w : start_caps_w);
    const float origin_y = tree->boxes[container].content_box.y;
    std::vector<float> col_y(num_cols, origin_y + inline_gap);
    if (inline_rev) {
        float by = origin_y + grid_h - inline_gap;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (c < col_hints.size() && col_hints[c].collapsed) col_y[c] = by;
            else {
                by -= col_heights[c];
                col_y[c] = by;
                by -= inline_gap;
            }
        }
    } else {
        float ty = origin_y + inline_gap;
        for (size_t c = 0U; c < num_cols; ++c) {
            col_y[c] = ty;
            if (c >= col_hints.size() || !col_hints[c].collapsed) ty += col_heights[c] + inline_gap;
        }
    }
    std::vector<float> row_x(num_rows, origin_x + block_gap);
    if (row_rev) {
        float rx = origin_x + grid_w - block_gap;
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) row_x[r] = rx;
            else {
                rx -= row_widths[r];
                row_x[r] = rx;
                rx -= block_gap;
            }
        }
    } else {
        float lx = origin_x + block_gap;
        for (size_t r = 0U; r < num_rows; ++r) {
            row_x[r] = lx;
            if (!row_collapsed[r]) lx += row_widths[r] + block_gap;
        }
    }

    float grid_left = row_x.front(), grid_right = row_x.front() + row_widths.front();
    for (size_t r = 1U; r < num_rows; ++r) {
        grid_left = std::min(grid_left, row_x[r]);
        grid_right = std::max(grid_right, row_x[r] + row_widths[r]);
    }
    float grid_top = col_y.front(), grid_bot = col_y.front() + col_heights.front();
    for (size_t c = 1U; c < num_cols; ++c) {
        grid_top = std::min(grid_top, col_y[c]);
        grid_bot = std::max(grid_bot, col_y[c] + col_heights[c]);
    }
    const float grid_rows_span_w = std::max(kZeroPx, grid_right - grid_left);
    const float grid_cols_span_h = std::max(kZeroPx, grid_bot - grid_top);

    for (size_t r = 0U; r < rows.size(); ++r) {
        if (rows[r].row_box != GRAVITY_BOX_INVALID) {
            BoxRecord& rb = tree->boxes[rows[r].row_box];
            rb.border_box = GravityRect{row_x[r], grid_top, row_widths[r], grid_cols_span_h};
            rb.content_box = rb.border_box;
        }
    }
    auto set_vcol_rect = [&](GravityBoxId box_id, size_t c_start, size_t c_cnt) {
        if (c_start >= num_cols || c_cnt == 0U) return;
        const size_t c_end = std::min(num_cols, c_start + c_cnt);
        float y0 = col_y[c_start], y1 = col_y[c_start] + col_heights[c_start];
        for (size_t c = c_start + 1U; c < c_end; ++c) {
            y0 = std::min(y0, col_y[c]);
            y1 = std::max(y1, col_y[c] + col_heights[c]);
        }
        BoxRecord& cb = tree->boxes[box_id];
        cb.border_box = GravityRect{grid_left, y0, grid_rows_span_w, std::max(kZeroPx, y1 - y0)};
        cb.content_box = cb.border_box;
    };
    size_t lci = 0U;
    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID && lci < num_cols;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
            const size_t sp = parse_positive_attr(tree->document, cb.dom_node, "span");
            set_vcol_rect(ch, lci, sp);
            lci += sp;
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            const size_t cgs = lci;
            bool had_c = false;
            for (GravityBoxId gc = cb.first_child;
                 gc != GRAVITY_BOX_INVALID && lci < num_cols;
                 gc = tree->boxes[gc].next_sibling) {
                if (tree->boxes[gc].style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
                    had_c = true;
                    const size_t sp = parse_positive_attr(tree->document, tree->boxes[gc].dom_node, "span");
                    set_vcol_rect(gc, lci, sp);
                    lci += sp;
                }
            }
            if (!had_c) {
                const size_t sp = parse_positive_attr(tree->document, cb.dom_node, "span");
                set_vcol_rect(ch, cgs, sp);
                lci += sp;
            } else {
                set_vcol_rect(ch, cgs, lci - cgs);
            }
        }
    }

    std::vector<float> cell_v_bl(cells.size(), 0.0F);
    std::vector<bool> cell_v_bl_ok(cells.size(), false);
    std::vector<float> row_v_max_bl(num_rows, 0.0F);
    std::vector<bool> row_v_has_bl(num_rows, false);

    auto first_vert_inline_center = [&](GravityBoxId cell_id, bool& out_ok) noexcept -> float {
        out_ok = false;
        const BoxRecord& cell_b = tree->boxes[cell_id];
        std::vector<GravityBoxId> stk{cell_id};
        size_t visits = 0U;
        const size_t max_v = tree->boxes.size() * 2U;
        while (!stk.empty() && visits < max_v) {
            const GravityBoxId cur = stk.back();
            stk.pop_back();
            ++visits;
            const BoxRecord& cb = tree->boxes[cur];
            if (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty() && cb.border_box.width > 0.0F) {
                const float line_w = std::min(cb.border_box.width,
                                              std::max(cb.style.font_size_px, cb.style.line_height_px));
                const float lx = row_rev ? (cb.border_box.x + cb.border_box.width - line_w) : cb.border_box.x;
                out_ok = true;
                return lx + line_w * 0.5F;
            }
            if (cb.kind == GRAVITY_BOX_INLINE_BLOCK && cur != cell_id) {
                const bool is_br_el = (cb.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                                       gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR);
                if (!is_br_el) {
                    out_ok = true;
                    return cb.border_box.x + cb.border_box.width * 0.5F;
                }
            }
            std::vector<GravityBoxId> chs;
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                if (!is_out_of_flow(tree->boxes[ch]) && tree->boxes[ch].style.float_mode == GRAVITY_FLOAT_NONE) {
                    chs.push_back(ch);
                }
            }
            for (size_t i = chs.size(); i > 0U; --i) stk.push_back(chs[i - 1U]);
        }
        return row_rev ? (cell_b.border_box.x + cell_b.border_box.width * 0.5F)
                       : (cell_b.border_box.x + cell_b.border_box.width * 0.5F);
    };

    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        BoxRecord& cb = tree->boxes[ce.box];
        float target_w = 0.0F;
        size_t vis_r = 0U;
        for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
            if (!row_collapsed[r]) {
                target_w += row_widths[r];
                ++vis_r;
            }
        }
        if (vis_r > 1U) target_w += block_gap * static_cast<float>(vis_r - 1U);
        const float orig_bw = cb.border_box.width;
        const float hc = cb.padding.left + cb.padding.right + cb.border.left + cb.border.right;
        const float vc = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
        cb.content_box.width = std::max(cb.content_box.width, std::max(0.0F, target_w - hc));
        cb.content_box.height = std::max(cb.content_box.height, std::max(0.0F, cell_span_h[ci] - vc));
        update_border_box_from_content(cb);
        if (row_rev && cb.border_box.width > orig_bw + kTableEps) {
            const float stretch_dx = cb.border_box.width - orig_bw;
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                if (!is_out_of_flow(tree->boxes[ch])) shift_box_subtree(tree, ch, stretch_dx, 0.0F);
            }
        }

        size_t first_r = row_rev ? std::min(num_rows - 1U, ce.row + ce.rowspan - 1U) : ce.row;
        size_t first_c = inline_rev ? std::min(num_cols - 1U, ce.col + ce.colspan - 1U) : ce.col;
        shift_box_subtree(tree, ce.box, row_x[first_r] - cb.border_box.x, col_y[first_c] - cb.border_box.y);

        static constexpr uint8_t kCellVerticalAlignTop = 1U;
        static constexpr uint8_t kCellVerticalAlignMiddle = 2U;
        static constexpr uint8_t kCellVerticalAlignBottom = 3U;
        const GravityComputedStyleExt* cell_ex = box_ext(tree, ce.box);
        const uint8_t valign = cell_ex != nullptr ? cell_ex->vertical_align : 0U;
        const bool cell_is_vert = (cell_ex != nullptr && is_vertical_writing_mode(cell_ex->writing_mode));
        if ((valign == kCellVerticalAlignTop || valign == kCellVerticalAlignMiddle ||
             valign == kCellVerticalAlignBottom) &&
            cb.first_child != GRAVITY_BOX_INVALID) {
            if (cell_is_vert) {
                /* CSS Tables 3 / CSS Writing Modes 3 §4.1: vertical-align aligns cell contents along
                 * the cell's own block progression axis (physical X for vertical cells). */
                const bool cell_rl = is_vertical_rl_order(cell_ex->writing_mode);
                bool has_in_flow = false;
                float min_cx = std::numeric_limits<float>::infinity();
                float max_cx = -std::numeric_limits<float>::infinity();
                for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    const BoxRecord& chb = tree->boxes[ch];
                    if (is_out_of_flow(chb)) continue;
                    has_in_flow = true;
                    min_cx = std::min(min_cx, chb.border_box.x - chb.margin.left);
                    max_cx = std::max(max_cx, chb.border_box.x + chb.border_box.width + chb.margin.right);
                }
                if (has_in_flow && std::isfinite(min_cx) && std::isfinite(max_cx)) {
                    const float used_b = std::max(kZeroPx, max_cx - min_cx);
                    const float avail_b = cb.content_box.width;
                    if (avail_b > used_b + kTableEps) {
                        float target_min_x = min_cx;
                        if (valign == kCellVerticalAlignMiddle) {
                            target_min_x = cb.content_box.x + (avail_b - used_b) * kHalfBorder;
                        } else if (valign == kCellVerticalAlignTop) {
                            target_min_x = cell_rl ? (cb.content_box.x + avail_b - used_b) : cb.content_box.x;
                        } else {
                            target_min_x = cell_rl ? cb.content_box.x : (cb.content_box.x + avail_b - used_b);
                        }
                        const float shift_x = target_min_x - min_cx;
                        if (std::fabs(shift_x) > kTableEps) {
                            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                                 ch = tree->boxes[ch].next_sibling) {
                                if (!is_out_of_flow(tree->boxes[ch])) {
                                    shift_box_subtree(tree, ch, shift_x, kZeroPx);
                                }
                            }
                        }
                    }
                }
            } else if (valign == kCellVerticalAlignMiddle || valign == kCellVerticalAlignBottom) {
                /* CSS Writing Modes 3 §4.1: orthogonal horizontal cell in a vertical table aligns
                 * along its own block-flow axis (physical Y: over=top, under=bottom). */
                float children_bottom = cb.content_box.y;
                for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    const BoxRecord& chb = tree->boxes[ch];
                    if (is_out_of_flow(chb)) continue;
                    children_bottom = std::max(
                        children_bottom, chb.border_box.y + chb.border_box.height + chb.margin.bottom);
                }
                const float cell_bot = cb.content_box.y + cb.content_box.height;
                if (cell_bot > children_bottom + kTableEps) {
                    const float extra_v = cell_bot - children_bottom;
                    const float shift_y =
                        (valign == kCellVerticalAlignBottom) ? extra_v : (extra_v * kHalfBorder);
                    if (shift_y > kTableEps) {
                        for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            if (!is_out_of_flow(tree->boxes[ch])) {
                                shift_box_subtree(tree, ch, kZeroPx, shift_y);
                            }
                        }
                    }
                }
            }
        }
        if ((valign == 0U || valign >= 4U) && ce.rowspan == 1U && ce.row < num_rows && !row_collapsed[ce.row]) {
            bool has_vbl = false;
            const float center_x = first_vert_inline_center(ce.box, has_vbl);
            if (has_vbl) {
                const float dist = row_rev ? ((cb.border_box.x + cb.border_box.width) - center_x)
                                           : (center_x - cb.border_box.x);
                cell_v_bl[ci] = dist;
                cell_v_bl_ok[ci] = true;
                if (!row_v_has_bl[ce.row] || dist > row_v_max_bl[ce.row]) {
                    row_v_max_bl[ce.row] = dist;
                    row_v_has_bl[ce.row] = true;
                }
            }
        }
    }
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        if (!cell_v_bl_ok[ci] || ce.row >= num_rows || !row_v_has_bl[ce.row]) continue;
        const float delta = row_v_max_bl[ce.row] - cell_v_bl[ci];
        if (delta <= kTableEps) continue;
        const float shift_x = row_rev ? -delta : delta;
        BoxRecord& cb = tree->boxes[ce.box];
        for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            if (!is_out_of_flow(tree->boxes[ch])) shift_box_subtree(tree, ch, shift_x, 0.0F);
        }
    }

    if (build_lat) {
        std::vector<float> gx(num_rows + 1U, grid_left - origin_x);
        for (size_t vr = 0U; vr < num_rows; ++vr) {
            const size_t lr = row_rev ? (num_rows - 1U - vr) : vr;
            gx[vr] = row_x[lr] - origin_x;
            gx[vr + 1U] = (row_x[lr] + row_widths[lr]) - origin_x;
        }
        std::vector<float> gy(num_cols + 1U, grid_top - origin_y);
        for (size_t vc = 0U; vc < num_cols; ++vc) {
            const size_t lc = inline_rev ? (num_cols - 1U - vc) : vc;
            gy[vc] = col_y[lc] - origin_y;
            gy[vc + 1U] = (col_y[lc] + col_heights[lc]) - origin_y;
        }
        auto active_ew = [](const VCollapsedEdge& e) noexcept -> float {
            return (e.style == GRAVITY_BORDER_NONE || e.style == GRAVITY_BORDER_HIDDEN ||
                    e.width <= kTableEps || e.color.a == 0U)
                       ? 0.0F
                       : e.width;
        };
        for (size_t cb_i = 0U; cb_i <= num_cols; ++cb_i) {
            for (size_t vr = 0U; vr < num_rows; ++vr) {
                const VCollapsedEdge& e = phys_h[cb_i * num_rows + vr];
                if (active_ew(e) <= kTableEps) continue;
                const float hw = e.width * kHalfBorder;
                float l_ext = 0.0F, r_ext = 0.0F;
                if (cb_i > 0U) l_ext = std::max(l_ext, active_ew(phys_v[(cb_i - 1U) * (num_rows + 1U) + vr]) * kHalfBorder);
                if (cb_i < num_cols) l_ext = std::max(l_ext, active_ew(phys_v[cb_i * (num_rows + 1U) + vr]) * kHalfBorder);
                if (cb_i > 0U) r_ext = std::max(r_ext, active_ew(phys_v[(cb_i - 1U) * (num_rows + 1U) + vr + 1U]) * kHalfBorder);
                if (cb_i < num_cols) r_ext = std::max(r_ext, active_ew(phys_v[cb_i * (num_rows + 1U) + vr + 1U]) * kHalfBorder);
                tree->collapsed_border_segs.push_back(GravityCollapsedBorderSeg{
                    container, GravityRect{gx[vr] - l_ext, gy[cb_i] - hw, std::max(0.0F, (gx[vr + 1U] + r_ext) - (gx[vr] - l_ext)), e.width},
                    e.style, e.color, false});
            }
        }
        for (size_t vc = 0U; vc < num_cols; ++vc) {
            for (size_t rb_i = 0U; rb_i <= num_rows; ++rb_i) {
                const VCollapsedEdge& e = phys_v[vc * (num_rows + 1U) + rb_i];
                if (active_ew(e) <= kTableEps) continue;
                const float hw = e.width * kHalfBorder;
                float t_ext = 0.0F, b_ext = 0.0F;
                if (rb_i > 0U) t_ext = std::max(t_ext, active_ew(phys_h[vc * num_rows + (rb_i - 1U)]) * kHalfBorder);
                if (rb_i < num_rows) t_ext = std::max(t_ext, active_ew(phys_h[vc * num_rows + rb_i]) * kHalfBorder);
                if (rb_i > 0U) b_ext = std::max(b_ext, active_ew(phys_h[(vc + 1U) * num_rows + (rb_i - 1U)]) * kHalfBorder);
                if (rb_i < num_rows) b_ext = std::max(b_ext, active_ew(phys_h[(vc + 1U) * num_rows + rb_i]) * kHalfBorder);
                tree->collapsed_border_segs.push_back(GravityCollapsedBorderSeg{
                    container, GravityRect{gx[rb_i] - hw, gy[vc] - t_ext, e.width, std::max(0.0F, (gy[vc + 1U] + b_ext) - (gy[vc] - t_ext))},
                    e.style, e.color, true});
            }
        }
    }

    out_used_height = grid_h;
}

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
                            float avail_border_box_w) {
    out_used_height = kZeroPx;
    BoxRecord& tbox = tree->boxes[container];
    std::vector<TableRowEntry> rows;
    std::vector<GravityBoxId> captions;
    collect_all_table_parts(tree, container, rows, captions, &tree->deferred_oof_boxes);
    std::vector<VisualRowGroupRole> early_rg_roles;
    collect_ordered_rowgroup_roles(tree, container, has_definite_height, content_height, early_rg_roles);
    if (rows.empty() && captions.empty() && early_rg_roles.empty()) {
        if (!has_definite_width) {
            tree->boxes[container].content_box.width = clamp_dimension_box(
                tree, container, true, kZeroPx, tbox.style.min_width, tbox.style.max_width,
                content_width, nullptr);
        }
        const float pct_h_basis = (container_content_height > 0.0F) ? container_content_height : kZeroPx;
        float empty_raw_h = has_definite_height ? content_height : kZeroPx;
        const GravityComputedStyleExt* empty_tex = box_ext(tree, container);
        if (tbox.is_stretched_grid_item && empty_tex != nullptr && empty_tex->has_aspect_ratio &&
            empty_tex->aspect_ratio > 0.0F && content_width > 0.0F) {
            const bool is_bb_t = (tbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            const float h_chr_t = tbox.padding.left + tbox.padding.right +
                                  tbox.border.left + tbox.border.right;
            const float v_chr_t = tbox.padding.top + tbox.padding.bottom +
                                  tbox.border.top + tbox.border.bottom;
            const float ar_h =
                is_bb_t
                    ? std::max(kZeroPx, (content_width + h_chr_t) / empty_tex->aspect_ratio - v_chr_t)
                    : (content_width / empty_tex->aspect_ratio);
            empty_raw_h = std::max(empty_raw_h, ar_h);
        }
        out_used_height = clamp_dimension_box(
            tree, container, false, empty_raw_h,
            tbox.style.min_height, tbox.style.max_height, pct_h_basis, nullptr);
        return;
    }

    const GravityComputedStyleExt* tbl_ex = box_ext(tree, container);
    const GravityCssWritingMode tbl_wm =
        (tbl_ex != nullptr) ? tbl_ex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    if (is_vertical_writing_mode(tbl_wm)) {
        layout_vertical_table_container(tree, styles, container, tbl_wm, rows, captions, content_width,
                                        content_height, container_content_height, has_definite_width,
                                        has_definite_height, opts, depth, out_used_height);
        return;
    }

    const bool collapsed = (tbox.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    if (collapsed) {
        tbox.padding = GravityEdgeSizes{};
        tbox.style.padding = GravityCssEdges{};
    }
    const float h_gap = collapsed ? kZeroPx : tbox.style.border_spacing_x_px;
    const float v_gap = collapsed ? kZeroPx : tbox.style.border_spacing_y_px;

    std::vector<TableColumnHint> col_hints;
    std::vector<TableColSpanBorder> col_span_borders;
    collect_table_columns(tree, tree->document, container, has_definite_width ? content_width : kZeroPx,
                          col_hints, &col_span_borders);

    const bool tbl_has_cs_w =
        (tbl_ex != nullptr &&
         (tbl_ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U);
    const bool is_max_content_w =
        !tbl_has_cs_w && (tree->boxes[container].style.width.unit == GRAVITY_LEN_MAX_CONTENT);
    const bool fixed_layout =
        has_definite_width && !is_max_content_w &&
        (tree->boxes[container].style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED);

    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    if (!rows.empty()) {
        build_table_topology(tree, tree->document, rows, cells, num_cols, num_rows);
        finalize_table_grid_and_merge_columns(fixed_layout, collapsed, col_hints, cells, num_cols);
    }

    /* CSS 2.2 §17.6.2 collapsing border lattice resolution BEFORE column sizing */
    const bool tbl_rtl = (tree->boxes[container].style.direction == GRAVITY_DIRECTION_RTL);
    std::vector<CollapsedEdge> h_lattice;
    std::vector<CollapsedEdge> v_lattice;
    const bool build_collapsed_lattice = (collapsed && num_cols > 0U && num_rows > 0U && !cells.empty());
    if (collapsed && !build_collapsed_lattice) {
        BoxRecord& mut_t = tree->boxes[container];
        const GravityEdgeSizes old_tbl_b = mut_t.border;
        mut_t.border = GravityEdgeSizes{};
        mut_t.style.border_width = GravityCssEdges{};
        for (size_t s = 0U; s < 4U; ++s) mut_t.style.border_style[s] = GRAVITY_BORDER_NONE;
        mut_t.content_box.x -= old_tbl_b.left;
        mut_t.content_box.y -= old_tbl_b.top;
        if (has_definite_width && mut_t.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            content_width += (old_tbl_b.left + old_tbl_b.right);
            mut_t.content_box.width = content_width;
        }
        if (has_definite_height && mut_t.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            content_height += (old_tbl_b.top + old_tbl_b.bottom);
        }
        update_border_box_from_content(mut_t);
    }
    if (build_collapsed_lattice) {
        constexpr size_t kBT = 0U, kBR = 1U, kBB = 2U, kBL = 3U;
        float outer_max[4]{};
        resolve_collapsed_border_grid(tree, container, rows, col_span_borders, cells, num_cols,
                                      num_rows, content_width, tbl_rtl, h_lattice, v_lattice,
                                      outer_max, nullptr);
        BoxRecord& mut_t = tree->boxes[container];
        const GravityEdgeSizes old_tbl_b = mut_t.border;
        auto set_half_tbl_b = [&](float full_w, GravityCssLength& lw,
                                  GravityCssBorderStyle& ls, float& out_b) {
            const float hb = full_w * kHalfBorder;
            out_b = hb;
            lw = GravityCssLength{GRAVITY_LEN_PX, hb, 0.0F};
            ls = (hb > kTableEps) ? GRAVITY_BORDER_SOLID : GRAVITY_BORDER_NONE;
        };
        set_half_tbl_b(outer_max[kBT], mut_t.style.border_width.top, mut_t.style.border_style[kBT], mut_t.border.top);
        set_half_tbl_b(outer_max[kBR], mut_t.style.border_width.right, mut_t.style.border_style[kBR], mut_t.border.right);
        set_half_tbl_b(outer_max[kBB], mut_t.style.border_width.bottom, mut_t.style.border_style[kBB], mut_t.border.bottom);
        set_half_tbl_b(outer_max[kBL], mut_t.style.border_width.left, mut_t.style.border_style[kBL], mut_t.border.left);
        mut_t.content_box.x += (mut_t.border.left - old_tbl_b.left);
        mut_t.content_box.y += (mut_t.border.top - old_tbl_b.top);
        if (has_definite_width && mut_t.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            content_width = std::max(
                kZeroPx, content_width + (old_tbl_b.left + old_tbl_b.right) -
                             (mut_t.border.left + mut_t.border.right));
            mut_t.content_box.width = content_width;
        } else if (!has_definite_width && avail_border_box_w > kZeroPx) {
            const float cap_content = std::max(
                kZeroPx, avail_border_box_w - (mut_t.border.left + mut_t.border.right));
            if (content_width > cap_content + kTableEps) {
                content_width = cap_content;
                mut_t.content_box.width = content_width;
            }
        }
        if (has_definite_height && mut_t.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            content_height = std::max(
                kZeroPx, content_height + (old_tbl_b.top + old_tbl_b.bottom) -
                             (mut_t.border.top + mut_t.border.bottom));
        }

        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            const TableCellEntry& ce = cells[ci];
            BoxRecord& cb = tree->boxes[ce.box];
            cb.style.margin = {};
            const size_t vc0 = tbl_rtl ? (num_cols - (ce.col + ce.colspan)) : ce.col;
            const size_t vc1 = vc0 + ce.colspan;
            CollapsedEdge et{}, eb{}, el{}, er{};
            for (size_t vc = vc0; vc < vc1 && vc < num_cols; ++vc) {
                et = resolve_winning_collapsed_edge(et, h_lattice[ce.row * num_cols + vc]);
                eb = resolve_winning_collapsed_edge(eb, h_lattice[(ce.row + ce.rowspan) * num_cols + vc]);
            }
            for (size_t rr = ce.row; rr < ce.row + ce.rowspan && rr < num_rows; ++rr) {
                el = resolve_winning_collapsed_edge(el, v_lattice[rr * (num_cols + 1U) + vc0]);
                er = resolve_winning_collapsed_edge(er, v_lattice[rr * (num_cols + 1U) + vc1]);
            }
            auto set_cell_half = [](const CollapsedEdge& e, GravityCssLength& lw,
                                    GravityCssBorderStyle& ls, GravityCssColor& lc) {
                const float hw = (e.style == GRAVITY_BORDER_HIDDEN || e.style == GRAVITY_BORDER_NONE)
                                     ? 0.0F
                                     : (e.width * kHalfBorder);
                lw = GravityCssLength{GRAVITY_LEN_PX, hw, kZeroPx};
                ls = (hw > kTableEps) ? e.style : GRAVITY_BORDER_NONE;
                lc = e.color;
            };
            set_cell_half(et, cb.style.border_width.top, cb.style.border_style[0], cb.style.border_top_color);
            set_cell_half(er, cb.style.border_width.right, cb.style.border_style[1], cb.style.border_right_color);
            set_cell_half(eb, cb.style.border_width.bottom, cb.style.border_style[2], cb.style.border_bottom_color);
            set_cell_half(el, cb.style.border_width.left, cb.style.border_style[3], cb.style.border_left_color);
        }
    }

    if (!cells.empty()) {
        const float init_h_sp =
            (num_cols > 0U && num_rows > 0U) ? (h_gap * static_cast<float>(num_cols + 1U)) : kZeroPx;
        const float cell_pct_basis =
            has_definite_width ? std::max(kZeroPx, content_width - init_h_sp) : kZeroPx;
        populate_table_cell_sizes(tree, styles, opts, false, fixed_layout, cell_pct_basis, cells);
    }

    std::vector<float> col_widths;
    std::vector<bool> col_collapsed(num_cols, false);
    for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
        col_collapsed[c] = col_hints[c].collapsed;
    }
    if (has_definite_width && !captions.empty()) {
        const BoxRecord& tb_chk = tree->boxes[container];
        const float tbl_h_chk =
            tb_chk.padding.left + tb_chk.padding.right + tb_chk.border.left + tb_chk.border.right;
        float cap_min_w = kZeroPx;
        for (const GravityBoxId cap : captions) {
            const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
            cap_min_w = std::max(cap_min_w, std::max(kZeroPx, ci.min_content_width - tbl_h_chk));
        }
        if (cap_min_w > content_width + kTableEps) {
            content_width = cap_min_w;
            tree->boxes[container].content_box.width = content_width;
        }
    }
    float total_h_spacing = kZeroPx;
    float eff_content_limit = content_width;
    if (num_cols > 0U && num_rows > 0U) {
        total_h_spacing = h_gap * static_cast<float>(num_cols + 1U);
        const BoxRecord* t_parent =
            (tbox.parent != GRAVITY_BOX_INVALID && tbox.parent < tree->boxes.size())
                ? &tree->boxes[tbox.parent]
                : nullptr;
        const bool expand_shrink_to_avail =
            !has_definite_width && !is_max_content_w && avail_border_box_w > kZeroPx &&
            (t_parent == nullptr ||
             (t_parent->kind != GRAVITY_BOX_FLEX && t_parent->kind != GRAVITY_BOX_GRID));
        const BoxRecord& tb_outer_chk = tree->boxes[container];
        const float tbl_h_outer =
            tb_outer_chk.padding.left + tb_outer_chk.padding.right +
            tb_outer_chk.border.left + tb_outer_chk.border.right;
        if (expand_shrink_to_avail) {
            eff_content_limit = std::max(content_width, avail_border_box_w - tbl_h_outer);
        }
        const float avail_w = std::max(kZeroPx, eff_content_limit - total_h_spacing);
        solve_column_widths(tree->boxes[container], cells, col_hints, num_cols, h_gap, avail_w,
                            !has_definite_width || is_max_content_w, col_widths, is_max_content_w);
        bool any_col_collapsed = false;
        size_t visible_col_cnt = 0U;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (col_collapsed[c]) {
                col_widths[c] = kZeroPx;
                any_col_collapsed = true;
            } else {
                ++visible_col_cnt;
            }
        }
        if (any_col_collapsed) {
            total_h_spacing = visible_col_cnt > 0U
                                  ? (h_gap * static_cast<float>(visible_col_cnt + 1U))
                                  : kZeroPx;
        }
        const float avail_post_w = std::max(kZeroPx, content_width - total_h_spacing);
        if (has_definite_width && !any_col_collapsed && !col_widths.empty()) {
            double col_sum_d = 0.0;
            for (const float cw : col_widths) col_sum_d += static_cast<double>(cw);
            const double diff_d = static_cast<double>(avail_post_w) - col_sum_d;
            if (std::fabs(diff_d) <= 0.05 && std::fabs(diff_d) > 0.0) {
                col_widths.back() = std::max(kZeroPx, static_cast<float>(static_cast<double>(col_widths.back()) + diff_d));
            }
        }
        float min_table_w = total_h_spacing;
        {
            std::vector<float> min_col(num_cols, 0.0F);
            for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
                if (!col_collapsed[c] && col_hints[c].min_w > 0.0F) min_col[c] = col_hints[c].min_w;
            }
            for (const TableCellEntry& ce : cells) {
                if (ce.colspan == 1U && !col_collapsed[ce.col]) {
                    min_col[ce.col] = std::max(min_col[ce.col], ce.min_w);
                }
            }
            for (size_t c = 0U; c < num_cols; ++c) min_table_w += min_col[c];
        }
        float used_table_w = total_h_spacing;
        for (const float cw : col_widths) used_table_w += cw;
        if (!has_definite_width || any_col_collapsed) {
            const BoxRecord& tb_chk = tree->boxes[container];
            const float tbl_h_chk =
                tb_chk.padding.left + tb_chk.padding.right + tb_chk.border.left + tb_chk.border.right;
            float max_cap_w = used_table_w;
            for (const GravityBoxId cap : captions) {
                const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
                max_cap_w = std::max(max_cap_w, std::max(kZeroPx, ci.min_content_width - tbl_h_chk));
            }
            const BoxRecord& tb_ro = tree->boxes[container];
            const float base_tgt = any_col_collapsed ? used_table_w : std::min(eff_content_limit, max_cap_w);
            float clamped_w = clamp_dimension_box(
                tree, container, true, base_tgt,
                tb_ro.style.min_width, tb_ro.style.max_width, eff_content_limit, nullptr);
            clamped_w = std::max(min_table_w, clamped_w);
            tree->boxes[container].content_box.width = clamped_w;
            if (std::fabs(clamped_w - used_table_w) > kTableEps && used_table_w > total_h_spacing) {
                const float target_cols_w = std::max(kZeroPx, clamped_w - total_h_spacing);
                const float cur_cols_w = used_table_w - total_h_spacing;
                const float scale = cur_cols_w > kTableEps ? (target_cols_w / cur_cols_w) : 1.0F;
                for (float& cw : col_widths) cw *= scale;
            }
        } else if (!any_col_collapsed &&
                   used_table_w > tree->boxes[container].content_box.width + kTableEps) {
            tree->boxes[container].content_box.width = used_table_w;
        }
    } else if (!has_definite_width) {
        const BoxRecord& tb_chk = tree->boxes[container];
        const float tbl_h_chk =
            tb_chk.padding.left + tb_chk.padding.right + tb_chk.border.left + tb_chk.border.right;
        float max_cap_w = kZeroPx;
        for (const GravityBoxId cap : captions) {
            const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
            max_cap_w = std::max(max_cap_w, std::max(kZeroPx, ci.max_content_width - tbl_h_chk));
        }
        const BoxRecord& tb_ro = tree->boxes[container];
        tree->boxes[container].content_box.width = clamp_dimension_box(
            tree, container, true, std::min(content_width, max_cap_w),
            tb_ro.style.min_width, tb_ro.style.max_width, content_width, nullptr);
    }

    std::vector<GravityBoxId> top_captions;
    std::vector<GravityBoxId> bot_captions;
    for (const GravityBoxId cap : captions) {
        const GravityComputedStyleExt* cap_ex = box_ext(tree, cap);
        if (cap_ex != nullptr && cap_ex->caption_side_bottom) {
            bot_captions.push_back(cap);
        } else {
            top_captions.push_back(cap);
        }
    }

    const BoxRecord& tbl_ref = tree->boxes[container];
    const GravityComputedStyleExt* tbl_paint_ex = box_ext(tree, container);
    const bool tbl_has_paint_contain =
        (tbl_paint_ex != nullptr && (tbl_paint_ex->contain_flags & GRAVITY_CONTAIN_PAINT) != 0U);
    const float tbl_h_chrome =
        tbl_ref.padding.left + tbl_ref.padding.right + tbl_ref.border.left + tbl_ref.border.right;
    const float cap_box_x = tbl_ref.content_box.x - tbl_ref.padding.left - tbl_ref.border.left;
    const float cap_avail_w = tbl_ref.content_box.width + tbl_h_chrome;
    const float tbl_outer_top_y = tbl_ref.content_box.y - tbl_ref.padding.top - tbl_ref.border.top;
    float top_cap_y = tbl_outer_top_y;
    for (const GravityBoxId cap : top_captions) {
        BoxRecord& cap_b = tree->boxes[cap];
        if (tbl_has_paint_contain) {
            if (cap_b.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE) {
                cap_b.style.overflow_x = GRAVITY_OVERFLOW_CLIP;
            }
            if (cap_b.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
                cap_b.style.overflow_y = GRAVITY_OVERFLOW_CLIP;
            }
        }
        const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
        cap_b.content_box.x = cap_box_x + cm.left;
        cap_b.content_box.y = top_cap_y + cm.top;
        layout_box_node(tree, styles, cap, cap_avail_w, kZeroPx, true, opts, depth + 1U);
        {
            const BoxRecord& cap_done = tree->boxes[cap];
            const bool ml_auto = (cap_done.style.margin.left.unit == GRAVITY_LEN_AUTO);
            const bool mr_auto = (cap_done.style.margin.right.unit == GRAVITY_LEN_AUTO);
            if (ml_auto || mr_auto) {
                const float cap_rem = std::max(kZeroPx, cap_avail_w - cap_done.border_box.width - cm.left - cm.right);
                const float add_ml = (ml_auto && mr_auto) ? (cap_rem * 0.5F) : (ml_auto ? cap_rem : 0.0F);
                if (add_ml > kTableEps) shift_box_subtree(tree, cap, add_ml, kZeroPx);
            }
        }
        top_cap_y += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
    }
    const float top_caps_h = std::max(kZeroPx, top_cap_y - tbl_outer_top_y);
    const float grid_content_y = tree->boxes[container].content_box.y + top_caps_h;

    std::vector<VisualRowGroupRole> ordered_rg_roles;
    collect_ordered_rowgroup_roles(tree, container, has_definite_height, content_height, ordered_rg_roles);

    if (num_cols == 0U || num_rows == 0U) {
        const float pct_h_basis = (container_content_height > 0.0F) ? container_content_height : kZeroPx;
        const float grid_avail_h =
            tbox.is_stretched_grid_item ? std::max(kZeroPx, content_height - top_caps_h) : content_height;
        const float raw_grid_h = has_definite_height ? grid_avail_h : kZeroPx;
        float grid_h = clamp_dimension_box(tree, container, false, raw_grid_h, tbox.style.min_height,
                                           tbox.style.max_height, pct_h_basis, nullptr);
        const float inner_x = tree->boxes[container].content_box.x;
        const float inner_w = tree->boxes[container].content_box.width;
        if (num_rows > 0U) {
            std::vector<bool> zc_collapsed(num_rows, false);
            std::vector<float> zc_heights(num_rows, kZeroPx);
            std::vector<bool> zc_fixed(num_rows, false);
            std::vector<bool> zc_pct(num_rows, false);
            size_t vis_cnt = 0U;
            for (size_t r = 0U; r < rows.size() && r < num_rows; ++r) {
                const bool rb_col = (rows[r].row_box != GRAVITY_BOX_INVALID &&
                                     tree->boxes[rows[r].row_box].style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
                const bool rg_col = (rows[r].rowgroup_box != GRAVITY_BOX_INVALID &&
                                     tree->boxes[rows[r].rowgroup_box].style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
                zc_collapsed[r] = rb_col || rg_col;
                if (!zc_collapsed[r]) ++vis_cnt;
            }
            resolve_row_explicit_heights_and_apply_groups(
                tree, rows, ordered_rg_roles, zc_collapsed, kZeroPx, has_definite_height,
                content_height, zc_heights, zc_fixed, zc_pct, true, true);
            /* HTML5 / CSS Tables: empty rows without columns do not expand auto-height tables via border-spacing alone */
            float rg_min_sum = kZeroPx;
            for (const VisualRowGroupRole& rgr : ordered_rg_roles) {
                if (rgr.is_fixed) rg_min_sum += rgr.explicit_px;
            }
            const float tot_vgap =
                (vis_cnt > 0U && (has_definite_height || rg_min_sum > kTableEps))
                    ? (v_gap * static_cast<float>(vis_cnt + 1U))
                    : kZeroPx;
            float rows_sum = tot_vgap;
            for (size_t r = 0U; r < num_rows; ++r) rows_sum += zc_heights[r];
            /* Normative CSS Tables 3 / HTML5 Table Formatting step 3B (html5-table-formatting-1.html):
             * empty 0xN display:table with explicit positive height does not expand to row heights.
             * Inline-tables with zero specified height (baseline-table.html) still respect explicit <tr> heights. */
            const bool allow_empty_tr_expand =
                !has_definite_height ||
                (tbox.style.display == GRAVITY_DISPLAY_INLINE_TABLE && raw_grid_h <= kTableEps);
            grid_h = std::max(
                grid_h,
                allow_empty_tr_expand ? std::max(rows_sum, rg_min_sum + tot_vgap)
                                      : (rg_min_sum + tot_vgap));
            grid_h = clamp_dimension_box(tree, container, false, grid_h, tbox.style.min_height,
                                         tbox.style.max_height, pct_h_basis, nullptr);
            if (grid_h > rows_sum + kTableEps) {
                std::vector<ExcessDistItem> items;
                items.reserve(num_rows);
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (zc_collapsed[r]) continue;
                    const VisualRowGroupRole* rgr =
                        (r < rows.size()) ? find_rowgroup_role(ordered_rg_roles, rows[r].rowgroup_box) : nullptr;
                    const bool is_body = (rgr == nullptr) || rgr->is_body;
                    const bool rg_fix = (rgr != nullptr && rgr->is_fixed);
                    const bool rg_pct = (rgr != nullptr && rgr->is_pct);
                    items.push_back(ExcessDistItem{
                        is_body, zc_fixed[r] || rg_fix, zc_pct[r] || rg_pct, false, &zc_heights[r]});
                }
                distribute_table_excess_uniform(
                    static_cast<double>(grid_h) - static_cast<double>(rows_sum), items);
            }
            const float eff_vgap = (tot_vgap > kTableEps) ? v_gap : kZeroPx;
            float cur_y = grid_content_y + eff_vgap;
            std::vector<GravityBoxId> uniq_rgs;
            for (size_t r = 0U; r < rows.size() && r < num_rows; ++r) {
                const float rh = zc_collapsed[r] ? kZeroPx : zc_heights[r];
                if (rows[r].row_box != GRAVITY_BOX_INVALID) {
                    BoxRecord& rb = tree->boxes[rows[r].row_box];
                    rb.border_box = GravityRect{inner_x, cur_y, inner_w, rh};
                    rb.content_box = rb.border_box;
                }
                const GravityBoxId rg = rows[r].rowgroup_box;
                if (rg != GRAVITY_BOX_INVALID) {
                    if (std::find(uniq_rgs.begin(), uniq_rgs.end(), rg) == uniq_rgs.end()) {
                        uniq_rgs.push_back(rg);
                        BoxRecord& rgb = tree->boxes[rg];
                        rgb.border_box = GravityRect{inner_x, cur_y, inner_w, rh};
                        rgb.content_box = rgb.border_box;
                    } else {
                        BoxRecord& rgb = tree->boxes[rg];
                        const float ntop = std::min(rgb.border_box.y, cur_y);
                        const float nbot = std::max(rgb.border_box.y + rgb.border_box.height, cur_y + rh);
                        rgb.border_box.y = ntop;
                        rgb.border_box.height = std::max(kZeroPx, nbot - ntop);
                        rgb.content_box = rgb.border_box;
                    }
                }
                if (!zc_collapsed[r]) cur_y += rh + eff_vgap;
            }
        } else if (!ordered_rg_roles.empty()) {
            const size_t nrg = ordered_rg_roles.size();
            std::vector<float> rg_heights(nrg, kZeroPx);
            float sum_rg = kZeroPx;
            for (size_t i = 0U; i < nrg; ++i) {
                rg_heights[i] = ordered_rg_roles[i].explicit_px;
                sum_rg += rg_heights[i];
            }
            grid_h = std::max(grid_h, sum_rg);
            if (grid_h > sum_rg + kTableEps) {
                std::vector<ExcessDistItem> items;
                items.reserve(nrg);
                for (size_t i = 0U; i < nrg; ++i) {
                    items.push_back(ExcessDistItem{
                        ordered_rg_roles[i].is_body, ordered_rg_roles[i].is_fixed,
                        ordered_rg_roles[i].is_pct, false, &rg_heights[i]});
                }
                distribute_table_excess_uniform(
                    static_cast<double>(grid_h) - static_cast<double>(sum_rg), items);
            }
            float cur_y = grid_content_y;
            for (size_t i = 0U; i < nrg; ++i) {
                BoxRecord& rgb = tree->boxes[ordered_rg_roles[i].box];
                rgb.border_box = GravityRect{inner_x, cur_y, inner_w, rg_heights[i]};
                rgb.content_box = rgb.border_box;
                cur_y += rg_heights[i];
            }
        }
        float bot_cap_y = grid_content_y + grid_h + tbl_ref.padding.bottom + tbl_ref.border.bottom;
        const float bot_start_y = bot_cap_y;
        for (const GravityBoxId cap : bot_captions) {
            BoxRecord& cap_b = tree->boxes[cap];
            if (tbl_has_paint_contain) {
                if (cap_b.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE) {
                    cap_b.style.overflow_x = GRAVITY_OVERFLOW_CLIP;
                }
                if (cap_b.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
                    cap_b.style.overflow_y = GRAVITY_OVERFLOW_CLIP;
                }
            }
            const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
            cap_b.content_box.x = cap_box_x + cm.left;
            cap_b.content_box.y = bot_cap_y + cm.top;
            layout_box_node(tree, styles, cap, cap_avail_w, kZeroPx, true, opts, depth + 1U);
            {
                const BoxRecord& cap_done = tree->boxes[cap];
                const bool ml_auto = (cap_done.style.margin.left.unit == GRAVITY_LEN_AUTO);
                const bool mr_auto = (cap_done.style.margin.right.unit == GRAVITY_LEN_AUTO);
                if (ml_auto || mr_auto) {
                    const float cap_rem = std::max(kZeroPx, cap_avail_w - cap_done.border_box.width - cm.left - cm.right);
                    const float add_ml = (ml_auto && mr_auto) ? (cap_rem * 0.5F) : (ml_auto ? cap_rem : 0.0F);
                    if (add_ml > kTableEps) shift_box_subtree(tree, cap, add_ml, kZeroPx);
                }
            }
            bot_cap_y += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
        }
        const float bot_caps_h = std::max(kZeroPx, bot_cap_y - bot_start_y);
        out_used_height = top_caps_h + grid_h + bot_caps_h;
        if (tbox.is_stretched_grid_item && has_definite_height &&
            std::fabs(out_used_height - content_height) <= kTableEps) {
            out_used_height = content_height;
        }
        return;
    }

    std::vector<bool> row_collapsed(num_rows, false);
    for (size_t r = 0U; r < rows.size() && r < num_rows; ++r) {
        const bool rb_col = (rows[r].row_box != GRAVITY_BOX_INVALID &&
                             tree->boxes[rows[r].row_box].style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
        const bool rg_col = (rows[r].rowgroup_box != GRAVITY_BOX_INVALID &&
                             tree->boxes[rows[r].rowgroup_box].style.visibility == GRAVITY_VISIBILITY_COLLAPSE);
        row_collapsed[r] = rb_col || rg_col;
    }

    std::vector<float> col_x(num_cols, tree->boxes[container].content_box.x + h_gap);
    if (tbl_rtl) {
        float rx = tree->boxes[container].content_box.x + tree->boxes[container].content_box.width - h_gap;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (col_collapsed[c]) {
                col_x[c] = rx;
            } else {
                rx -= col_widths[c];
                col_x[c] = rx;
                rx -= h_gap;
            }
        }
    } else {
        float lx = tree->boxes[container].content_box.x + h_gap;
        for (size_t c = 0U; c < num_cols; ++c) {
            col_x[c] = lx;
            if (!col_collapsed[c]) {
                lx += col_widths[c] + h_gap;
            }
        }
    }

    std::vector<float> row_heights(num_rows, kZeroPx);
    std::vector<bool> row_has_fixed_h(num_rows, false);
    std::vector<bool> row_has_pct_h(num_rows, false);
    resolve_row_explicit_heights_and_apply_groups(
        tree, rows, ordered_rg_roles, std::vector<bool>(num_rows, false), v_gap,
        has_definite_height, content_height, row_heights, row_has_fixed_h, row_has_pct_h,
        true, false);
    std::vector<float> cell_span_w(cells.size(), kZeroPx);
    std::vector<bool> cell_had_suppressed_pct(cells.size(), false);
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        TableCellEntry& ce = cells[ci];
        size_t span_vis_cols = 0U;
        bool has_collapsed_col = false;
        float span_w = 0.0F;
        for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
            if (col_collapsed[c]) {
                has_collapsed_col = true;
            } else {
                span_w += col_widths[c];
                ++span_vis_cols;
            }
        }
        if (span_vis_cols > 1U) {
            span_w += h_gap * static_cast<float>(span_vis_cols - 1U);
        }
        cell_span_w[ci] = span_w;
        BoxRecord& cb = tree->boxes[ce.box];
        if (has_collapsed_col && span_vis_cols == 0U) {
            cb.style.visibility = GRAVITY_VISIBILITY_COLLAPSE;
        } else if (has_collapsed_col) {
            cb.synthetic_clip = true;
        }
        cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
        const GravityCssLength saved_w = cb.style.width;
        const GravityCssLength saved_max_w = cb.style.max_width;
        const GravityCssBoxSizing saved_bs = cb.style.box_sizing;
        const GravityCssEdges saved_pad = cb.style.padding;
        constexpr float kTwoGaps = 2.0F;
        const float tbl_pad_basis = std::max(
            kZeroPx, tree->boxes[container].content_box.width - ((num_cols > 0U) ? (kTwoGaps * h_gap) : kZeroPx));
        const GravityEdgeSizes c_pad = resolve_edges_px(cb.style.padding, tbl_pad_basis);
        const GravityEdgeSizes c_brd = resolve_edges_px(cb.style.border_width, span_w);
        const float c_h_chrome = c_pad.left + c_pad.right + c_brd.left + c_brd.right;
        const bool is_quirks_cell =
            (tree->document != nullptr &&
             gravity_document_quirks_mode(tree->document) == GRAVITY_QUIRKS_YES);
        const float pass1_w = (saved_bs == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? span_w
                                  : std::max(kZeroPx, span_w - c_h_chrome);
        if (is_quirks_cell) {
            cb.style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
            cb.style.width = GravityCssLength{GRAVITY_LEN_PX, pass1_w + c_h_chrome, kZeroPx};
        } else {
            cb.style.width = GravityCssLength{GRAVITY_LEN_PX, pass1_w, kZeroPx};
        }
        cb.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, kZeroPx, kZeroPx};
        cb.style.padding = GravityCssEdges{
            GravityCssLength{GRAVITY_LEN_PX, c_pad.top, kZeroPx},
            GravityCssLength{GRAVITY_LEN_PX, c_pad.right, kZeroPx},
            GravityCssLength{GRAVITY_LEN_PX, c_pad.bottom, kZeroPx},
            GravityCssLength{GRAVITY_LEN_PX, c_pad.left, kZeroPx},
        };

        /* During Pass-1 intrinsic row height, %-height children don't use provisional row/cell heights */
        struct SavedChildHeight {
            GravityBoxId bid = GRAVITY_BOX_INVALID;
            GravityCssLength height{};
        };
        std::vector<SavedChildHeight> suppressed_children;
        bool suppressed_for_definite_cell = false;
        const bool cell_has_definite_h =
            (cb.style.height.unit != GRAVITY_LEN_AUTO && cb.style.height.unit != GRAVITY_LEN_NONE &&
             (!len_contains_pct(cb.style.height) || has_definite_height));
        for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            BoxRecord& chb = tree->boxes[ch];
            if (is_out_of_flow(chb) || chb.kind == GRAVITY_BOX_TEXT) continue;
            const bool is_pct_child =
                (chb.style.height.unit == GRAVITY_LEN_PERCENT || chb.style.height.unit == GRAVITY_LEN_CALC);
            if (!is_pct_child) continue;
            const bool is_scroll_child =
                (chb.style.overflow_y == GRAVITY_OVERFLOW_SCROLL ||
                 chb.style.overflow_y == GRAVITY_OVERFLOW_AUTO);
            if ((cb.style.height.unit == GRAVITY_LEN_AUTO || cb.style.height.unit == GRAVITY_LEN_NONE) &&
                is_scroll_child) {
                suppressed_children.push_back(SavedChildHeight{ch, chb.style.height});
                chb.style.height = GravityCssLength{GRAVITY_LEN_PX, kZeroPx, kZeroPx};
            } else if (cell_has_definite_h) {
                suppressed_children.push_back(SavedChildHeight{ch, chb.style.height});
                chb.style.height = GravityCssLength{GRAVITY_LEN_PX, kZeroPx, kZeroPx};
                suppressed_for_definite_cell = true;
            }
        }
        cell_had_suppressed_pct[ci] = suppressed_for_definite_cell;
        layout_box_node(tree, styles, ce.box, span_w, content_height, true, opts, depth + 1U);
        for (const SavedChildHeight& sc : suppressed_children) {
            tree->boxes[sc.bid].style.height = sc.height;
        }
        tree->boxes[ce.box].style.width = saved_w;
        tree->boxes[ce.box].style.max_width = saved_max_w;
        tree->boxes[ce.box].style.box_sizing = saved_bs;
        tree->boxes[ce.box].style.padding = saved_pad;

        if (ce.rowspan == 1U) {
            row_heights[ce.row] = std::max(row_heights[ce.row], tree->boxes[ce.box].border_box.height);
            if (cell_has_definite_h) row_has_fixed_h[ce.row] = true;
        }
    }

    /* Distribute excess from multi-row rowspan cells (end-row first, inner enclosed first, tallest first) */
    std::vector<size_t> rowspan_order;
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        if (cells[ci].rowspan > 1U) rowspan_order.push_back(ci);
    }
    std::stable_sort(rowspan_order.begin(), rowspan_order.end(), [&](size_t a, size_t b) noexcept {
        const size_t end_a = std::min(num_rows, cells[a].row + cells[a].rowspan);
        const size_t end_b = std::min(num_rows, cells[b].row + cells[b].rowspan);
        if (end_a != end_b) return end_a < end_b;
        if (cells[a].rowspan != cells[b].rowspan) return cells[a].rowspan < cells[b].rowspan;
        if (cells[a].row != cells[b].row) return cells[a].row < cells[b].row;
        return tree->boxes[cells[a].box].border_box.height >
               tree->boxes[cells[b].box].border_box.height;
    });
    for (const size_t ci : rowspan_order) {
        const TableCellEntry& ce = cells[ci];
        const size_t r_end = std::min(num_rows, ce.row + ce.rowspan);
        const BoxRecord& rcb = tree->boxes[ce.box];
        const float cell_h = rcb.border_box.height;
        const bool equal_empty_rows =
            (v_gap > kTableEps &&
             (rcb.style.height.unit == GRAVITY_LEN_AUTO || rcb.style.height.unit == GRAVITY_LEN_NONE));
        distribute_row_span_excess(row_heights, row_collapsed, v_gap, ce.row, r_end, cell_h,
                                   &row_has_fixed_h, equal_empty_rows);
    }
    resolve_row_explicit_heights_and_apply_groups(
        tree, rows, ordered_rg_roles, row_collapsed, v_gap, has_definite_height, content_height,
        row_heights, row_has_fixed_h, row_has_pct_h, false, true);

    size_t visible_row_cnt = 0U;
    for (size_t r = 0U; r < num_rows; ++r) {
        if (!row_collapsed[r]) ++visible_row_cnt;
    }

    /* CSS 2.2 §17.5.5: Compute row heights INCLUDING collapsed rows first, then collapse them out */
    {
        double rows_sum_d = (num_rows > 0U)
                                ? (static_cast<double>(v_gap) * static_cast<double>(num_rows + 1U))
                                : 0.0;
        for (size_t r = 0U; r < num_rows; ++r) {
            rows_sum_d += static_cast<double>(row_heights[r]);
        }
        const float rows_sum = static_cast<float>(rows_sum_d);
        const float pct_h_basis =
            (container_content_height > 0.0F) ? container_content_height : kZeroPx;
        float bot_caps_est_h = kZeroPx;
        if (tbox.is_stretched_grid_item) {
            for (const GravityBoxId cap : bot_captions) {
                BoxRecord& cap_b = tree->boxes[cap];
                const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
                FloatTracker cap_fl;
                layout_box_node(tree, styles, cap, cap_avail_w, content_height, true, opts, depth + 1U,
                                &cap_fl, 0.0F, nullptr);
                bot_caps_est_h += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
            }
        }
        const float grid_target_def_h =
            tbox.is_stretched_grid_item
                ? std::max(kZeroPx, content_height - top_caps_h - bot_caps_est_h)
                : content_height;
        /* CSS Sizing L4 §5.2 & CSS Table L3 §3.1: a stretched display:table grid item
         * with an explicit aspect-ratio derives its preferred height from its stretched
         * inline size and treats specified height as a minimum. */
        float ar_tbl_h = kZeroPx;
        const GravityComputedStyleExt* tex = box_ext(tree, container);
        if (tbox.is_stretched_grid_item && tex != nullptr && tex->has_aspect_ratio &&
            tex->aspect_ratio > 0.0F && content_width > 0.0F) {
            const bool is_bb_t = (tbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            const float h_chr_t = tbox.padding.left + tbox.padding.right +
                                  tbox.border.left + tbox.border.right;
            const float v_chr_t = tbox.padding.top + tbox.padding.bottom +
                                  tbox.border.top + tbox.border.bottom;
            ar_tbl_h =
                is_bb_t
                    ? std::max(kZeroPx, (content_width + h_chr_t) / tex->aspect_ratio - v_chr_t)
                    : (content_width / tex->aspect_ratio);
        }
        const float raw_target_h =
            std::max(ar_tbl_h,
                     has_definite_height ? std::max(rows_sum, grid_target_def_h) : rows_sum);
        const float clamped_tbl_h = clamp_dimension_box(
            tree, container, false, raw_target_h, tbox.style.min_height, tbox.style.max_height,
            pct_h_basis, nullptr);
        const float desired_tbl_h = std::max(rows_sum, clamped_tbl_h);
        if (desired_tbl_h > rows_sum + kTableEps && num_rows > 0U) {
            std::vector<bool> tbl_row_fixed_h = row_has_fixed_h;
            std::vector<bool> tbl_row_pct_h = row_has_pct_h;
            for (const TableCellEntry& ce : cells) {
                if (ce.rowspan == 1U && ce.row < num_rows) {
                    const GravityCssLength ch = tree->boxes[ce.box].style.height;
                    if (ch.unit != GRAVITY_LEN_AUTO && ch.unit != GRAVITY_LEN_NONE) {
                        tbl_row_fixed_h[ce.row] = true;
                        if (len_contains_pct(ch)) tbl_row_pct_h[ce.row] = true;
                    }
                }
            }
            std::vector<ExcessDistItem> items;
            items.reserve(num_rows);
            for (size_t r = 0U; r < num_rows; ++r) {
                const VisualRowGroupRole* rgr =
                    (r < rows.size()) ? find_rowgroup_role(ordered_rg_roles, rows[r].rowgroup_box) : nullptr;
                const bool is_body = (rgr == nullptr) || rgr->is_body;
                const bool rg_fix = (rgr != nullptr && rgr->is_fixed);
                const bool rg_pct = (rgr != nullptr && rgr->is_pct);
                items.push_back(ExcessDistItem{
                    is_body, tbl_row_fixed_h[r] || rg_fix, tbl_row_pct_h[r] || rg_pct,
                    true, &row_heights[r]});
            }
            distribute_table_excess_uniform(static_cast<double>(desired_tbl_h) - rows_sum_d, items);
        }
    }
    for (size_t r = 0U; r < num_rows; ++r) {
        if (row_collapsed[r]) {
            row_heights[r] = kZeroPx;
        }
    }

    std::vector<float> row_y(num_rows, grid_content_y + v_gap);
    double cur_ry_d = static_cast<double>(grid_content_y) +
                      (visible_row_cnt > 0U ? static_cast<double>(v_gap) : 0.0);
    double sum_vis_h_d = 0.0;
    for (size_t r = 0U; r < num_rows; ++r) {
        row_y[r] = static_cast<float>(cur_ry_d);
        if (!row_collapsed[r]) {
            cur_ry_d += static_cast<double>(row_heights[r]) + static_cast<double>(v_gap);
            sum_vis_h_d += static_cast<double>(row_heights[r]);
        }
    }

    /* Position row wrapper boxes, row-group boxes, and col/colgroup layer rects */
    float grid_cells_left = col_x.front();
    float grid_cells_right = col_x.front();
    for (size_t c = 0U; c < num_cols; ++c) {
        grid_cells_left = std::min(grid_cells_left, col_x[c]);
        grid_cells_right = std::max(grid_cells_right, col_x[c] + col_widths[c]);
    }
    const float grid_cells_w = std::max(kZeroPx, grid_cells_right - grid_cells_left);
    const float grid_rows_top = row_y.front();
    const double grid_rows_gaps_d =
        (visible_row_cnt > 1U) ? (static_cast<double>(v_gap) * static_cast<double>(visible_row_cnt - 1U))
                               : 0.0;
    const float grid_rows_h =
        (visible_row_cnt > 0U)
            ? static_cast<float>(sum_vis_h_d + grid_rows_gaps_d)
            : std::max(kZeroPx, (row_y.back() + row_heights.back()) - grid_rows_top);

    std::vector<GravityBoxId> unique_rowgroups;
    for (size_t r = 0U; r < rows.size(); ++r) {
        if (rows[r].row_box != GRAVITY_BOX_INVALID) {
            BoxRecord& rb = tree->boxes[rows[r].row_box];
            rb.border_box = GravityRect{grid_cells_left, row_y[r], grid_cells_w, row_heights[r]};
            rb.content_box = rb.border_box;
        }
        const GravityBoxId rg = rows[r].rowgroup_box;
        if (rg != GRAVITY_BOX_INVALID) {
            if (std::find(unique_rowgroups.begin(), unique_rowgroups.end(), rg) ==
                unique_rowgroups.end()) {
                unique_rowgroups.push_back(rg);
                BoxRecord& rgb = tree->boxes[rg];
                rgb.border_box = GravityRect{grid_cells_left, row_y[r], grid_cells_w, row_heights[r]};
                rgb.content_box = rgb.border_box;
            } else {
                BoxRecord& rgb = tree->boxes[rg];
                const float cur_bot = rgb.border_box.y + rgb.border_box.height;
                const float next_top = std::min(rgb.border_box.y, row_y[r]);
                const float next_bot = std::max(cur_bot, row_y[r] + row_heights[r]);
                rgb.border_box.y = next_top;
                rgb.border_box.height = std::max(kZeroPx, next_bot - next_top);
                rgb.content_box = rgb.border_box;
            }
        }
    }
    /* Position empty row-group boxes (thead/tbody/tfoot with zero rows) in visual group order. */
    {
        float cur_rg_y = grid_rows_top;
        for (const VisualRowGroupRole& rgr : ordered_rg_roles) {
            if (std::find(unique_rowgroups.begin(), unique_rowgroups.end(), rgr.box) !=
                unique_rowgroups.end()) {
                cur_rg_y = tree->boxes[rgr.box].border_box.y + tree->boxes[rgr.box].border_box.height + v_gap;
            } else {
                BoxRecord& rgb = tree->boxes[rgr.box];
                rgb.border_box = GravityRect{grid_cells_left, cur_rg_y, kZeroPx, kZeroPx};
                rgb.content_box = rgb.border_box;
            }
        }
    }

    auto set_col_span_rect = [&](GravityBoxId box_id, size_t c_start, size_t c_cnt) {
        if (c_start >= num_cols || c_cnt == 0U) return;
        const size_t c_end = std::min(num_cols, c_start + c_cnt);
        float x0 = col_x[c_start];
        float x1 = col_x[c_start] + col_widths[c_start];
        for (size_t c = c_start + 1U; c < c_end; ++c) {
            x0 = std::min(x0, col_x[c]);
            x1 = std::max(x1, col_x[c] + col_widths[c]);
        }
        BoxRecord& cb = tree->boxes[box_id];
        cb.border_box = GravityRect{x0, grid_rows_top, std::max(kZeroPx, x1 - x0), grid_rows_h};
        cb.content_box = cb.border_box;
    };
    size_t layer_col_idx = 0U;
    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID && layer_col_idx < num_cols;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
            const size_t span = parse_positive_attr(tree->document, cb.dom_node, "span");
            set_col_span_rect(ch, layer_col_idx, span);
            layer_col_idx += span;
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            const size_t cg_start = layer_col_idx;
            bool had_cols = false;
            for (GravityBoxId gc = cb.first_child;
                 gc != GRAVITY_BOX_INVALID && layer_col_idx < num_cols;
                 gc = tree->boxes[gc].next_sibling) {
                if (tree->boxes[gc].style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
                    had_cols = true;
                    const size_t span = parse_positive_attr(tree->document, tree->boxes[gc].dom_node, "span");
                    set_col_span_rect(gc, layer_col_idx, span);
                    layer_col_idx += span;
                }
            }
            if (!had_cols) {
                const size_t span = parse_positive_attr(tree->document, cb.dom_node, "span");
                set_col_span_rect(ch, cg_start, span);
                layer_col_idx += span;
            } else {
                set_col_span_rect(ch, cg_start, layer_col_idx - cg_start);
            }
        }
    }

    const double grid_content_h_d =
        sum_vis_h_d +
        ((visible_row_cnt > 0U) ? (static_cast<double>(v_gap) * static_cast<double>(visible_row_cnt + 1U))
                                : 0.0);
    const float grid_content_h = std::max(kZeroPx, static_cast<float>(grid_content_h_d));
    const float tbl_cb_w = tree->boxes[container].content_box.width;
    const float tbl_cb_h = has_definite_height ? content_height : 0.0F;

    /* Re-layout stretched cells for % child heights and align cell contents */
    std::vector<float> cell_bl_offsets(cells.size(), kZeroPx);
    std::vector<bool> cell_has_bl_align(cells.size(), false);
    std::vector<float> row_max_bl(num_rows, kZeroPx);
    std::vector<bool> row_has_bl(num_rows, false);
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        BoxRecord& cb = tree->boxes[ce.box];
        size_t span_vis = 0U;
        bool has_collapsed_in_span = false;
        double target_h_d = 0.0;
        for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
            if (row_collapsed[r]) {
                has_collapsed_in_span = true;
            } else {
                ++span_vis;
                target_h_d += static_cast<double>(row_heights[r]);
            }
        }
        if (span_vis > 1U) target_h_d += static_cast<double>(v_gap) * static_cast<double>(span_vis - 1U);
        float target_h = static_cast<float>(target_h_d);
        if (span_vis == 0U) {
            cb.style.visibility = GRAVITY_VISIBILITY_COLLAPSE;
            target_h = kZeroPx;
        }
        if (!has_collapsed_in_span &&
            (target_h > cb.border_box.height + 0.1F || cell_had_suppressed_pct[ci])) {
            const GravityCssLength saved_w = cb.style.width;
            const GravityCssLength saved_max_w = cb.style.max_width;
            const GravityCssLength saved_h = cb.style.height;
            const GravityCssBoxSizing saved_bs = cb.style.box_sizing;
            const GravityCssEdges saved_pad = cb.style.padding;
            constexpr float kTwoGaps = 2.0F;
            const float cell_pad_basis =
                std::max(kZeroPx, tbl_cb_w - ((num_cols > 0U) ? (kTwoGaps * h_gap) : kZeroPx));
            const GravityEdgeSizes r_pad = resolve_edges_px(cb.style.padding, cell_pad_basis);
            const float c_h_chrome = r_pad.left + r_pad.right + cb.border.left + cb.border.right;
            const float c_v_chrome = r_pad.top + r_pad.bottom + cb.border.top + cb.border.bottom;
            const float pass2_w = (saved_bs == GRAVITY_BOX_SIZING_BORDER_BOX)
                                      ? cell_span_w[ci]
                                      : std::max(kZeroPx, cell_span_w[ci] - c_h_chrome);
            const float pass2_h = (saved_bs == GRAVITY_BOX_SIZING_BORDER_BOX)
                                      ? target_h
                                      : std::max(kZeroPx, target_h - c_v_chrome);
            const bool is_quirks_cell =
                (tree->document != nullptr &&
                 gravity_document_quirks_mode(tree->document) == GRAVITY_QUIRKS_YES);
            const bool cell_def_h =
                (saved_h.unit != GRAVITY_LEN_AUTO && saved_h.unit != GRAVITY_LEN_NONE &&
                 (!len_contains_pct(saved_h) || has_definite_height));
            if (is_quirks_cell) {
                cb.style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
                cb.style.width = GravityCssLength{GRAVITY_LEN_PX, pass2_w + c_h_chrome, kZeroPx};
            } else {
                cb.style.width = GravityCssLength{GRAVITY_LEN_PX, pass2_w, kZeroPx};
            }
            cb.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, kZeroPx, kZeroPx};
            if (cell_def_h || has_definite_height) {
                cb.style.height =
                    GravityCssLength{GRAVITY_LEN_PX, is_quirks_cell ? target_h : pass2_h, kZeroPx};
            }
            cb.style.padding = GravityCssEdges{
                GravityCssLength{GRAVITY_LEN_PX, r_pad.top, kZeroPx},
                GravityCssLength{GRAVITY_LEN_PX, r_pad.right, kZeroPx},
                GravityCssLength{GRAVITY_LEN_PX, r_pad.bottom, kZeroPx},
                GravityCssLength{GRAVITY_LEN_PX, r_pad.left, kZeroPx},
            };
            cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
            layout_box_node(tree, styles, ce.box, cell_span_w[ci], target_h, true, opts, depth + 1U);
            tree->boxes[ce.box].style.width = saved_w;
            tree->boxes[ce.box].style.max_width = saved_max_w;
            tree->boxes[ce.box].style.height = saved_h;
            tree->boxes[ce.box].style.box_sizing = saved_bs;
            tree->boxes[ce.box].style.padding = saved_pad;
        }
        const float v_chrome = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
        if (has_collapsed_in_span) {
            cb.content_box.height = std::max(kZeroPx, target_h - v_chrome);
            cb.synthetic_clip = true;
            update_border_box_from_content(cb);
            if (target_h >= v_chrome) {
                cb.border_box.height = target_h;
                cb.precise_border_h = target_h_d;
            }
        } else {
            cb.content_box.height = std::max(kZeroPx, target_h - v_chrome);
            update_border_box_from_content(cb);
            cb.border_box.width = cell_span_w[ci];
            if (span_vis > 0U) cb.precise_border_h = target_h_d;
            const GravityComputedStyleExt* cell_ex = box_ext(tree, ce.box);
            const uint8_t valign = cell_ex != nullptr ? cell_ex->vertical_align : 0U;
            if ((valign == 0U || valign >= 4U) && ce.row < num_rows) {
                bool has_line_bl = false;
                float cbl = compute_box_baseline_offset(tree, ce.box, false, &has_line_bl, false, false);
                bool has_flow_child = false;
                if (!has_line_bl) {
                    float bottom_child_y = cb.border_box.y + cb.border.top + cb.padding.top;
                    for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        const BoxRecord& c_child = tree->boxes[ch];
                        if (is_out_of_flow(c_child)) continue;
                        has_flow_child = true;
                        bottom_child_y = std::max(
                            bottom_child_y, c_child.border_box.y + c_child.border_box.height + c_child.margin.bottom);
                    }
                    cbl = std::max(kZeroPx, bottom_child_y - cb.border_box.y);
                }
                /* CSS Tables 3 / CSS Align 3 §9.2: empty childless table cells do not synthesize
                 * a baseline that shifts sibling cells with real in-flow baselines downward. */
                if (has_line_bl || has_flow_child) {
                    cell_bl_offsets[ci] = cbl;
                    cell_has_bl_align[ci] = true;
                    if (!row_has_bl[ce.row] || cbl > row_max_bl[ce.row]) {
                        row_max_bl[ce.row] = cbl;
                        row_has_bl[ce.row] = true;
                    }
                }
            }
        }
    }
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        BoxRecord& cb = tree->boxes[ce.box];
        const bool has_collapsed_in_span = [&]() noexcept {
            for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
                if (row_collapsed[r]) return true;
            }
            return false;
        }();
        if (!has_collapsed_in_span) {
            static constexpr uint8_t kHorizTblValignTop = 1U;
            static constexpr uint8_t kHorizTblValignMiddle = 2U;
            static constexpr uint8_t kHorizTblValignBottom = 3U;
            const GravityComputedStyleExt* cell_ex = box_ext(tree, ce.box);
            const uint8_t valign = cell_ex != nullptr ? cell_ex->vertical_align : 0U;
            const bool cell_is_vert =
                (cell_ex != nullptr && is_vertical_writing_mode(cell_ex->writing_mode));
            if (cell_is_vert &&
                (valign == kHorizTblValignTop || valign == kHorizTblValignMiddle ||
                 valign == kHorizTblValignBottom) &&
                cb.first_child != GRAVITY_BOX_INVALID) {
                /* CSS Writing Modes 3 §4.1: orthogonal vertical table cell aligns its contents
                 * along its own block-flow axis (physical X: over=right in vertical-rl, left in vertical-lr). */
                const bool cell_rl = is_vertical_rl_order(cell_ex->writing_mode);
                bool has_in_flow = false;
                float min_cx = std::numeric_limits<float>::infinity();
                float max_cx = -std::numeric_limits<float>::infinity();
                for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    const BoxRecord& c_child = tree->boxes[ch];
                    if (is_out_of_flow(c_child)) continue;
                    has_in_flow = true;
                    min_cx = std::min(min_cx, c_child.border_box.x - c_child.margin.left);
                    max_cx = std::max(max_cx, c_child.border_box.x + c_child.border_box.width + c_child.margin.right);
                }
                if (has_in_flow && std::isfinite(min_cx) && std::isfinite(max_cx)) {
                    const float used_b = std::max(kZeroPx, max_cx - min_cx);
                    const float avail_b = cb.content_box.width;
                    if (avail_b > used_b + kTableEps) {
                        float target_min_x = min_cx;
                        if (valign == kHorizTblValignMiddle) {
                            target_min_x = cb.content_box.x + (avail_b - used_b) * kHalfBorder;
                        } else if (valign == kHorizTblValignTop) {
                            target_min_x = cell_rl ? (cb.content_box.x + avail_b - used_b) : cb.content_box.x;
                        } else {
                            target_min_x = cell_rl ? cb.content_box.x : (cb.content_box.x + avail_b - used_b);
                        }
                        const float shift_x = target_min_x - min_cx;
                        if (std::fabs(shift_x) > kTableEps) {
                            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                                 ch = tree->boxes[ch].next_sibling) {
                                if (!is_out_of_flow(tree->boxes[ch])) {
                                    shift_box_subtree(tree, ch, shift_x, kZeroPx);
                                }
                            }
                        }
                    }
                }
            } else {
                float v_shift = kZeroPx;
                if (valign == kHorizTblValignMiddle || valign == kHorizTblValignBottom) {
                    float children_bottom = cb.content_box.y;
                    for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        const BoxRecord& c_child = tree->boxes[ch];
                        if (is_out_of_flow(c_child)) continue;
                        children_bottom = std::max(
                            children_bottom, c_child.border_box.y + c_child.border_box.height + c_child.margin.bottom);
                    }
                    const float cell_bot = cb.content_box.y + cb.content_box.height;
                    static constexpr float kTableValignMinExtraPx = 0.1F;
                    if (cell_bot > children_bottom + kTableValignMinExtraPx) {
                        const float extra_v = cell_bot - children_bottom;
                        v_shift = (valign == kHorizTblValignBottom) ? extra_v : (extra_v * kHalfBorder);
                    }
                } else if (cell_has_bl_align[ci] && row_has_bl[ce.row]) {
                    v_shift = std::max(kZeroPx, row_max_bl[ce.row] - cell_bl_offsets[ci]);
                }
                if (v_shift > kTableEps) {
                    for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        if (!is_out_of_flow(tree->boxes[ch])) {
                            shift_box_subtree(tree, ch, kZeroPx, v_shift);
                        }
                    }
                }
            }
        }

        float cell_rel_dx = 0.0F;
        float cell_rel_dy = 0.0F;
        compute_relative_inset_offset(tree, ce.box, tbl_cb_w, tbl_cb_h, tbl_rtl, cell_rel_dx,
                                      cell_rel_dy);
        size_t first_vis_c = ce.col;
        if (tbl_rtl) {
            first_vis_c = std::min(num_cols - 1U, ce.col + ce.colspan - 1U);
            while (first_vis_c > ce.col && col_collapsed[first_vis_c]) --first_vis_c;
        } else {
            while (first_vis_c + 1U < num_cols && first_vis_c + 1U < ce.col + ce.colspan &&
                   col_collapsed[first_vis_c]) {
                ++first_vis_c;
            }
        }
        const float cell_left_x = col_x[first_vis_c];
        shift_box_subtree(tree, ce.box, (cell_left_x + cell_rel_dx) - cb.border_box.x,
                          (row_y[ce.row] + cell_rel_dy) - cb.border_box.y);
    }

    /* floor_w / s_rank local lambdas removed — reuse floor_collapsed_width & collapsed_style_rank */
    if (build_collapsed_lattice) {
        const float rel_origin_x = tree->boxes[container].content_box.x;
        const float rel_origin_y = tree->boxes[container].content_box.y;
        std::vector<float> gx(num_cols + 1U, grid_cells_left - rel_origin_x);
        for (size_t vc = 0U; vc < num_cols; ++vc) {
            const size_t lc = tbl_rtl ? (num_cols - 1U - vc) : vc;
            gx[vc] = col_x[lc] - rel_origin_x;
            gx[vc + 1U] = (col_x[lc] + col_widths[lc]) - rel_origin_x;
        }
        std::vector<float> gy(num_rows + 1U, grid_rows_top - rel_origin_y);
        for (size_t r = 0U; r < num_rows; ++r) {
            gy[r] = row_y[r] - rel_origin_y;
            gy[r + 1U] = (row_y[r] + row_heights[r]) - rel_origin_y;
        }
        auto active_edge_w = [](const CollapsedEdge& e) noexcept -> float {
            if (e.style == GRAVITY_BORDER_NONE || e.style == GRAVITY_BORDER_HIDDEN ||
                e.width <= kTableEps || e.color.a == 0U) {
                return 0.0F;
            }
            return e.width;
        };
        auto vertex_v_half_ext = [&](size_t rb, size_t bc) noexcept -> float {
            float mw = 0.0F;
            if (rb > 0U) mw = std::max(mw, active_edge_w(v_lattice[(rb - 1U) * (num_cols + 1U) + bc]));
            if (rb < num_rows) mw = std::max(mw, active_edge_w(v_lattice[rb * (num_cols + 1U) + bc]));
            return mw * kHalfBorder;
        };
        auto vertex_h_half_ext = [&](size_t rb, size_t bc) noexcept -> float {
            float mw = 0.0F;
            if (bc > 0U) mw = std::max(mw, active_edge_w(h_lattice[rb * num_cols + (bc - 1U)]));
            if (bc < num_cols) mw = std::max(mw, active_edge_w(h_lattice[rb * num_cols + bc]));
            return mw * kHalfBorder;
        };
        struct RankedSeg {
            GravityCollapsedBorderSeg seg{};
            float floor_w = 0.0F;
            int s_rank = 0;
            uint8_t prio = 0U;
            uint32_t seq = 0U;
        };
        std::vector<RankedSeg> ranked;
        uint32_t seg_seq = 0U;
        for (size_t rb = 0U; rb <= num_rows; ++rb) {
            for (size_t vc = 0U; vc < num_cols; ++vc) {
                const size_t lc = tbl_rtl ? (num_cols - 1U - vc) : vc;
                if (col_collapsed[lc]) continue;
                const CollapsedEdge& e = h_lattice[rb * num_cols + vc];
                if (active_edge_w(e) <= kTableEps) continue;
                const float hw = e.width * kHalfBorder;
                const float l_ext = vertex_v_half_ext(rb, vc);
                const float r_ext = vertex_v_half_ext(rb, vc + 1U);
                const float x0 = gx[vc] - l_ext;
                const float x1 = gx[vc + 1U] + r_ext;
                RankedSeg rs{};
                rs.seg = GravityCollapsedBorderSeg{
                    container, GravityRect{x0, gy[rb] - hw, std::max(0.0F, x1 - x0), e.width},
                    e.style, e.color, false};
                rs.floor_w = floor_collapsed_width(e.width);
                rs.s_rank = collapsed_style_rank(e.style);
                rs.prio = e.origin_prio;
                rs.seq = seg_seq++;
                ranked.push_back(rs);
            }
        }
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            for (size_t bc = 0U; bc <= num_cols; ++bc) {
                const CollapsedEdge& e = v_lattice[r * (num_cols + 1U) + bc];
                if (active_edge_w(e) <= kTableEps) continue;
                const float hw = e.width * kHalfBorder;
                const float t_ext = vertex_h_half_ext(r, bc);
                const float b_ext = vertex_h_half_ext(r + 1U, bc);
                const float y0 = gy[r] - t_ext;
                const float y1 = gy[r + 1U] + b_ext;
                RankedSeg rs{};
                rs.seg = GravityCollapsedBorderSeg{
                    container, GravityRect{gx[bc] - hw, y0, e.width, std::max(0.0F, y1 - y0)},
                    e.style, e.color, true};
                rs.floor_w = floor_collapsed_width(e.width);
                rs.s_rank = collapsed_style_rank(e.style);
                rs.prio = e.origin_prio;
                rs.seq = seg_seq++;
                ranked.push_back(rs);
            }
        }
        std::sort(ranked.begin(), ranked.end(), [](const RankedSeg& a, const RankedSeg& b) {
            if (a.floor_w != b.floor_w) return a.floor_w < b.floor_w;
            if (a.s_rank != b.s_rank) return a.s_rank < b.s_rank;
            if (a.prio != b.prio) return a.prio < b.prio;
            return a.seq < b.seq;
        });
        for (const RankedSeg& rs : ranked) {
            tree->collapsed_border_segs.push_back(rs.seg);
        }
    }

    /* Apply position: relative on tr (row_box) and thead/tbody/tfoot (rowgroup_box) subtrees */
    for (size_t r = 0U; r < rows.size(); ++r) {
        if (rows[r].row_box != GRAVITY_BOX_INVALID &&
            tree->boxes[rows[r].row_box].style.position == GRAVITY_POSITION_RELATIVE) {
            float rdx = 0.0F;
            float rdy = 0.0F;
            compute_relative_inset_offset(tree, rows[r].row_box, tbl_cb_w, tbl_cb_h, tbl_rtl, rdx,
                                          rdy);
            shift_box_subtree(tree, rows[r].row_box, rdx, rdy);
        }
    }
    for (const GravityBoxId rg : unique_rowgroups) {
        if (tree->boxes[rg].style.position == GRAVITY_POSITION_RELATIVE) {
            float rgdx = 0.0F;
            float rgdy = 0.0F;
            compute_relative_inset_offset(tree, rg, tbl_cb_w, tbl_cb_h, tbl_rtl, rgdx, rgdy);
            shift_box_subtree(tree, rg, rgdx, rgdy);
        }
    }

    float bot_cap_y = grid_content_y + grid_content_h + tbl_ref.padding.bottom + tbl_ref.border.bottom;
    const float bot_start_y = bot_cap_y;
    for (const GravityBoxId cap : bot_captions) {
        BoxRecord& cap_b = tree->boxes[cap];
        if (tbl_has_paint_contain) {
            if (cap_b.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE) {
                cap_b.style.overflow_x = GRAVITY_OVERFLOW_CLIP;
            }
            if (cap_b.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
                cap_b.style.overflow_y = GRAVITY_OVERFLOW_CLIP;
            }
        }
        const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
        cap_b.content_box.x = cap_box_x + cm.left;
        cap_b.content_box.y = bot_cap_y + cm.top;
        layout_box_node(tree, styles, cap, cap_avail_w, content_height, true, opts, depth + 1U);
        bot_cap_y += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
    }
    const float bot_caps_h = std::max(kZeroPx, bot_cap_y - bot_start_y);

    out_used_height = top_caps_h + grid_content_h + bot_caps_h;
    if (tbox.is_stretched_grid_item && has_definite_height &&
        std::fabs(out_used_height - content_height) <= kTableEps) {
        out_used_height = content_height;
    }
}

} /* namespace gravity::layout_internal */
