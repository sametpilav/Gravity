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

struct TableColumnHint {
    float explicit_w = -1.0F;
    float min_w = 0.0F;
    float max_w = std::numeric_limits<float>::infinity();
    float pct_w = -1.0F;
    bool has_definite_nonpct_pos = false;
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
    if ((cb.style.width.unit == GRAVITY_LEN_PX || cb.style.width.unit == GRAVITY_LEN_PERCENT ||
         cb.style.width.unit == GRAVITY_LEN_CALC) &&
        (!w_has_pct || allow_pct)) {
        const float w = resolve_box_prop_px(tree, col_box, "width", cb.style.width, basis_width, -1.0F);
        if (w >= 0.0F) out_hint.explicit_w = w;
        if (cb.style.width.unit == GRAVITY_LEN_PERCENT && cb.style.width.value > 0.0F) {
            out_hint.pct_w = cb.style.width.value;
        }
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
                           std::vector<TableColumnHint>& out_cols) {
    out_cols.clear();
    if (table_box == GRAVITY_BOX_INVALID) return;
    for (GravityBoxId ch = tree->boxes[table_box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
            const size_t span = parse_positive_attr(doc, cb.dom_node, "span");
            TableColumnHint hint{};
            extract_col_box_hint(tree, doc, ch, basis_width, hint);
            for (size_t k = 0U; k < span && out_cols.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                out_cols.push_back(hint);
            }
        } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            bool had_cols = false;
            TableColumnHint cg_hint{};
            extract_col_box_hint(tree, doc, ch, basis_width, cg_hint);
            for (GravityBoxId gc = cb.first_child;
                 gc != GRAVITY_BOX_INVALID;
                 gc = tree->boxes[gc].next_sibling) {
                if (tree->boxes[gc].style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
                    had_cols = true;
                    const size_t span = parse_positive_attr(doc, tree->boxes[gc].dom_node, "span");
                    TableColumnHint hint{};
                    extract_col_box_hint(tree, doc, gc, basis_width, hint);
                    if (hint.explicit_w < 0.0F && cg_hint.explicit_w >= 0.0F) {
                        hint.explicit_w = cg_hint.explicit_w;
                    }
                    if (!std::isfinite(hint.max_w) && std::isfinite(cg_hint.max_w)) {
                        hint.max_w = cg_hint.max_w;
                    }
                    for (size_t k = 0U; k < span && out_cols.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                        out_cols.push_back(hint);
                    }
                }
            }
            if (!had_cols) {
                const size_t span = parse_positive_attr(doc, cb.dom_node, "span");
                for (size_t k = 0U; k < span && out_cols.size() < GRAVITY_CSS_MAX_INLINE_TRACKS; ++k) {
                    out_cols.push_back(cg_hint);
                }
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
            entry.rowspan = rs;
            mark_occ(r, c, rs, cs);
            out_num_cols = std::max(out_num_cols, c + cs);
            out_num_rows = std::max(out_num_rows, r + rs);
            out_cells.push_back(entry);
            c += cs;
        }
    }
}

void populate_table_cell_sizes(const GravityLayoutTree* tree,
                               const GravityStyleTree* styles,
                               const GravityLayoutOptions& opts,
                               bool collapsed_half_estimate,
                               bool fixed_layout,
                               float basis_width,
                               std::vector<TableCellEntry>& cells) {
    (void)styles;
    for (TableCellEntry& entry : cells) {
        const BoxRecord& cb = tree->boxes[entry.box];
        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, entry.box, opts);
        const GravityEdgeSizes pad = resolve_edges_px(cb.style.padding, basis_width);
        const GravityEdgeSizes brd = resolve_edges_px(cb.style.border_width, basis_width);
        const float brd_h = (brd.left + brd.right) * (collapsed_half_estimate ? kHalfBorder : 1.0F);
        const float chrome_w = pad.left + pad.right + brd_h;
        entry.min_w = std::max(
            intr.min_content_width - (collapsed_half_estimate ? (brd.left + brd.right) * kHalfBorder : 0.0F),
            chrome_w);
        entry.max_w = std::max(
            intr.max_content_width - (collapsed_half_estimate ? (brd.left + brd.right) * kHalfBorder : 0.0F),
            entry.min_w);
        entry.unpct_max_w = entry.max_w;
        const bool mixed_auto_calc =
            (!fixed_layout && cb.style.width.unit == GRAVITY_LEN_CALC &&
             std::fabs(cb.style.width.percent) > kTableEps);
        if (!mixed_auto_calc &&
            (cb.style.width.unit == GRAVITY_LEN_PX || cb.style.width.unit == GRAVITY_LEN_PERCENT ||
             cb.style.width.unit == GRAVITY_LEN_CALC)) {
            if (cb.style.width.unit == GRAVITY_LEN_PERCENT && cb.style.width.value > 0.0F) {
                entry.pct_w = cb.style.width.value;
            }
            float wpx = resolve_box_prop_px(tree, entry.box, "width", cb.style.width, basis_width, -1.0F);
            if (wpx >= 0.0F) {
                if (cb.style.box_sizing == GRAVITY_BOX_SIZING_CONTENT_BOX &&
                    (fixed_layout || cb.style.width.unit != GRAVITY_LEN_PERCENT)) {
                    wpx += chrome_w;
                }
                entry.explicit_w = wpx;
                entry.min_w = std::max(entry.min_w, wpx);
                entry.max_w = std::max(entry.max_w, wpx);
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

void solve_column_widths(const BoxRecord& tbox,
                         const std::vector<TableCellEntry>& cells,
                         const std::vector<TableColumnHint>& col_hints,
                         size_t num_cols,
                         float avail_table_w,
                         bool shrink_to_content,
                         std::vector<float>& out_col_widths) {
    out_col_widths.assign(num_cols, 0.0F);
    if (num_cols == 0U) return;

    if (!shrink_to_content && tbox.style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED) {
        std::vector<bool> fixed_set(num_cols, false);
        float fixed_sum = 0.0F;
        size_t auto_cnt = 0U;
        for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
            if (col_hints[c].explicit_w >= 0.0F) {
                out_col_widths[c] = col_hints[c].explicit_w;
                fixed_set[c] = true;
                fixed_sum += col_hints[c].explicit_w;
            }
        }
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
    std::vector<float> col_unpct_max(num_cols, 0.0F);
    std::vector<float> col_pct(num_cols, 0.0F);
    std::vector<float> col_cap(num_cols, std::numeric_limits<float>::infinity());
    std::vector<bool> col_sized(num_cols, false);
    for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
        const TableColumnHint& ch = col_hints[c];
        if (ch.min_w > 0.0F) col_min[c] = std::max(col_min[c], ch.min_w);
        if (ch.pct_w > 0.0F) col_pct[c] = std::max(col_pct[c], ch.pct_w);
        if (ch.explicit_w >= 0.0F) {
            col_min[c] = std::max(col_min[c], ch.explicit_w);
            col_max[c] = std::max(col_max[c], ch.explicit_w);
            if (ch.pct_w <= 0.0F) col_unpct_max[c] = std::max(col_unpct_max[c], ch.explicit_w);
            col_sized[c] = true;
        }
        if (std::isfinite(ch.max_w)) col_cap[c] = ch.max_w;
    }
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan == 1U) {
            col_min[ce.col] = std::max(col_min[ce.col], ce.min_w);
            col_max[ce.col] = std::max(col_max[ce.col], ce.max_w);
            col_unpct_max[ce.col] = std::max(col_unpct_max[ce.col], ce.unpct_max_w);
            if (ce.pct_w > 0.0F) col_pct[ce.col] = std::max(col_pct[ce.col], ce.pct_w);
            if (ce.explicit_w >= 0.0F) col_sized[ce.col] = true;
        }
    }
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan <= 1U) continue;
        float span_min = 0.0F;
        float span_max = 0.0F;
        size_t unsized_cnt = 0U;
        const size_t c_end = std::min(num_cols, ce.col + ce.colspan);
        for (size_t c = ce.col; c < c_end; ++c) {
            span_min += col_min[c];
            span_max += col_max[c];
            if (!col_sized[c]) ++unsized_cnt;
        }
        const size_t target_cnt = (unsized_cnt > 0U) ? unsized_cnt : (c_end - ce.col);
        if (target_cnt == 0U) continue;
        if (ce.min_w > span_min) {
            const float add = (ce.min_w - span_min) / static_cast<float>(target_cnt);
            for (size_t c = ce.col; c < c_end; ++c) {
                if (unsized_cnt == 0U || !col_sized[c]) col_min[c] += add;
            }
        }
        if (ce.max_w > span_max) {
            const float add = (ce.max_w - span_max) / static_cast<float>(target_cnt);
            for (size_t c = ce.col; c < c_end; ++c) {
                if (unsized_cnt == 0U || !col_sized[c]) {
                    col_max[c] += add;
                    col_unpct_max[c] += add;
                }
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
    if (shrink_to_content) {
        float pct_req_w = sum_max;
        float sum_pct = 0.0F;
        float nonpct_max_sum = 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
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
                pct_req_w = avail_table_w;
            } else {
                pct_req_w = std::max(pct_req_w, nonpct_max_sum / (1.0F - sum_pct / kPercentDiv));
            }
        }
        effective_target_w = std::min(avail_table_w, std::max(sum_max, pct_req_w));
    }

    if (shrink_to_content && sum_max <= avail_table_w + kTableEps &&
        effective_target_w <= sum_max + kTableEps) {
        out_col_widths = col_max;
        return;
    }
    if (sum_min >= effective_target_w - kTableEps) {
        out_col_widths = col_min;
        return;
    }
    if (sum_max <= effective_target_w + kTableEps) {
        float extra = effective_target_w - sum_max;
        std::vector<bool> capped(num_cols, false);
        out_col_widths = col_max;
        for (size_t iter = 0U; iter < num_cols + 2U && extra > kTableEps; ++iter) {
            bool any_uncapped_unsized = false;
            size_t uncapped_cnt = 0U;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!capped[c] && out_col_widths[c] < col_cap[c] - kTableEps) {
                    ++uncapped_cnt;
                    if (!col_sized[c]) any_uncapped_unsized = true;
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
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!capped[c] && out_col_widths[c] < col_cap[c] - kTableEps &&
                    (!any_uncapped_unsized || !col_sized[c])) {
                    ++active_cnt;
                    weight_sum += out_col_widths[c];
                }
            }
            if (active_cnt == 0U) break;
            float used_add = 0.0F;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!capped[c] && out_col_widths[c] < col_cap[c] - kTableEps &&
                    (!any_uncapped_unsized || !col_sized[c])) {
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
    std::vector<GravityBoxId> captions;
    collect_all_table_parts(tree, table_box, rows, captions, nullptr);
    for (const GravityBoxId cap : captions) {
        const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
        res.min_content_width = std::max(res.min_content_width, ci.min_content_width);
        res.max_content_width = std::max(res.max_content_width, ci.max_content_width);
    }
    if (rows.empty()) return res;

    std::vector<TableColumnHint> col_hints;
    collect_table_columns(tree, tree->document, table_box, kZeroPx, col_hints);

    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    const bool tb_collapsed =
        (tree->boxes[table_box].style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    const bool tb_fixed =
        (tree->boxes[table_box].style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED);
    build_table_topology(tree, tree->document, rows, cells, num_cols, num_rows);
    populate_table_cell_sizes(tree, tree->styles, opts, tb_collapsed, tb_fixed, kZeroPx, cells);
    size_t col_hint_keep = num_cols;
    if (!tb_collapsed) {
        for (size_t c = col_hints.size(); c > num_cols; --c) {
            if (col_hints[c - 1U].has_definite_nonpct_pos) {
                col_hint_keep = c;
                break;
            }
        }
    }
    if (col_hints.size() > col_hint_keep) col_hints.resize(col_hint_keep);
    num_cols = std::max(num_cols, col_hints.size());
    if (num_cols == 0U) return res;

    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    for (size_t c = 0U; c < num_cols && c < col_hints.size(); ++c) {
        const TableColumnHint& ch = col_hints[c];
        if (ch.min_w > 0.0F) col_min[c] = std::max(col_min[c], ch.min_w);
        if (ch.explicit_w >= 0.0F) {
            col_min[c] = std::max(col_min[c], ch.explicit_w);
            col_max[c] = std::max(col_max[c], ch.explicit_w);
        }
    }
    for (const TableCellEntry& ce : cells) {
        if (ce.colspan == 1U) {
            col_min[ce.col] = std::max(col_min[ce.col], ce.min_w);
            col_max[ce.col] = std::max(col_max[ce.col], ce.max_w);
        }
    }
    for (size_t c = 0U; c < num_cols; ++c) {
        if (c < col_hints.size() && std::isfinite(col_hints[c].max_w)) {
            col_max[c] = std::min(col_max[c], std::max(col_min[c], col_hints[c].max_w));
        }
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
                            float container_content_height,
                            bool has_definite_width,
                            bool has_definite_height,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            float& out_used_height) {
    out_used_height = kZeroPx;
    BoxRecord& tbox = tree->boxes[container];
    std::vector<TableRowEntry> rows;
    std::vector<GravityBoxId> captions;
    collect_all_table_parts(tree, container, rows, captions, &tree->deferred_oof_boxes);
    if (rows.empty() && captions.empty()) {
        if (!has_definite_width) {
            tree->boxes[container].content_box.width = clamp_dimension_box(
                tree, container, true, kZeroPx, tbox.style.min_width, tbox.style.max_width,
                content_width, nullptr);
        }
        const float pct_h_basis = (container_content_height > 0.0F) ? container_content_height : kZeroPx;
        out_used_height = clamp_dimension_box(
            tree, container, false, has_definite_height ? content_height : kZeroPx,
            tbox.style.min_height, tbox.style.max_height, pct_h_basis, nullptr);
        return;
    }

    const bool collapsed = (tbox.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    const float h_gap = collapsed ? kZeroPx : tbox.style.border_spacing_x_px;
    const float v_gap = collapsed ? kZeroPx : tbox.style.border_spacing_y_px;

    std::vector<TableColumnHint> col_hints;
    collect_table_columns(tree, tree->document, container, has_definite_width ? content_width : kZeroPx,
                          col_hints);

    std::vector<TableCellEntry> cells;
    size_t num_cols = 0U;
    size_t num_rows = 0U;
    if (!rows.empty()) {
        build_table_topology(tree, tree->document, rows, cells, num_cols, num_rows);
        size_t col_hint_keep = num_cols;
        if (!collapsed) {
            for (size_t c = col_hints.size(); c > num_cols; --c) {
                if (col_hints[c - 1U].has_definite_nonpct_pos) {
                    col_hint_keep = c;
                    break;
                }
            }
        }
        if (col_hints.size() > col_hint_keep) col_hints.resize(col_hint_keep);
        num_cols = std::max(num_cols, col_hints.size());
    }

    /* CSS 2.2 §17.6.2 collapsing border resolution BEFORE column sizing so cell chrome is exact */
    struct CollapsedEdge {
        GravityCssBorderStyle style = GRAVITY_BORDER_NONE;
        float width = 0.0F;
        GravityCssColor color{};
        uint8_t origin_prio = 0U; /* 3=cell, 2=row, 1=rowgroup, 0=table */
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
    auto resolve_winning_edge = [&](CollapsedEdge a, CollapsedEdge b) noexcept -> CollapsedEdge {
        if (a.style == GRAVITY_BORDER_HIDDEN) {
            return CollapsedEdge{GRAVITY_BORDER_HIDDEN, 0.0F, {}, 3U};
        }
        if (b.style == GRAVITY_BORDER_HIDDEN) {
            return CollapsedEdge{GRAVITY_BORDER_HIDDEN, 0.0F, {}, 3U};
        }
        if (a.style == GRAVITY_BORDER_NONE) return b;
        if (b.style == GRAVITY_BORDER_NONE) return a;
        if (a.width > b.width + kTableEps) return a;
        if (b.width > a.width + kTableEps) return b;
        const int ra = style_rank(a.style);
        const int rb = style_rank(b.style);
        if (ra != rb) return (ra > rb) ? a : b;
        return (a.origin_prio >= b.origin_prio) ? a : b;
    };
    auto make_edge = [](const BoxRecord& br, size_t side, const GravityEdgeSizes& ew,
                        uint8_t prio) noexcept -> CollapsedEdge {
        const float w = (side == 0U) ? ew.top : ((side == 1U) ? ew.right : ((side == 2U) ? ew.bottom : ew.left));
        const GravityCssColor col =
            (side == 0U) ? br.style.border_top_color
                         : ((side == 1U) ? br.style.border_right_color
                                         : ((side == 2U) ? br.style.border_bottom_color
                                                         : br.style.border_left_color));
        const GravityCssBorderStyle st = br.style.border_style[side];
        return CollapsedEdge{st, (st == GRAVITY_BORDER_NONE || st == GRAVITY_BORDER_HIDDEN) ? 0.0F : w, col, prio};
    };

    const bool tbl_rtl = (tree->boxes[container].style.direction == GRAVITY_DIRECTION_RTL);
    if (collapsed && num_cols > 0U && num_rows > 0U && !cells.empty()) {
        std::vector<CollapsedEdge> cell_edges(cells.size() * 4U);
        std::vector<size_t> grid_map(num_rows * num_cols, kInvalidCellIdx);
        std::vector<GravityEdgeSizes> orig_bw(cells.size());
        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            const TableCellEntry& ce = cells[ci];
            orig_bw[ci] = resolve_edges_px(tree->boxes[ce.box].style.border_width, content_width);
            for (size_t rr = ce.row; rr < ce.row + ce.rowspan && rr < num_rows; ++rr) {
                for (size_t cc = ce.col; cc < ce.col + ce.colspan && cc < num_cols; ++cc) {
                    grid_map[rr * num_cols + cc] = ci;
                }
            }
        }
        const GravityEdgeSizes tbl_brd =
            resolve_edges_px(tree->boxes[container].style.border_width, content_width);
        constexpr size_t kBT = 0U, kBR = 1U, kBB = 2U, kBL = 3U;
        CollapsedEdge tbl_outer_half[4]{};
        bool tbl_outer_set[4]{};
        bool tbl_outer_uniform[4]{true, true, true, true};
        auto edges_equal = [](const CollapsedEdge& a, const CollapsedEdge& b) noexcept -> bool {
            return a.style == b.style && std::fabs(a.width - b.width) <= kTableEps &&
                   a.color.r == b.color.r && a.color.g == b.color.g &&
                   a.color.b == b.color.b && a.color.a == b.color.a;
        };
        auto record_outer = [&](size_t side, const CollapsedEdge& e) noexcept {
            if (!tbl_outer_set[side]) {
                tbl_outer_half[side] = e;
                tbl_outer_set[side] = true;
            } else {
                if (!edges_equal(tbl_outer_half[side], e)) tbl_outer_uniform[side] = false;
                tbl_outer_half[side] = resolve_winning_edge(tbl_outer_half[side], e);
            }
        };

        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            const TableCellEntry& ce = cells[ci];
            const BoxRecord& cb = tree->boxes[ce.box];
            CollapsedEdge e_top = make_edge(cb, kBT, orig_bw[ci], 3U);
            CollapsedEdge e_right = make_edge(cb, kBR, orig_bw[ci], 3U);
            CollapsedEdge e_bot = make_edge(cb, kBB, orig_bw[ci], 3U);
            CollapsedEdge e_left = make_edge(cb, kBL, orig_bw[ci], 3U);
            const size_t bot_r = std::min(num_rows - 1U, ce.row + ce.rowspan - 1U);
            const BoxRecord* rb_top =
                rows[ce.row].row_box != GRAVITY_BOX_INVALID ? &tree->boxes[rows[ce.row].row_box] : nullptr;
            const BoxRecord* rb_bot =
                rows[bot_r].row_box != GRAVITY_BOX_INVALID ? &tree->boxes[rows[bot_r].row_box] : nullptr;
            if (rb_top != nullptr) {
                const GravityEdgeSizes r_bw = resolve_edges_px(rb_top->style.border_width, content_width);
                e_top = resolve_winning_edge(e_top, make_edge(*rb_top, kBT, r_bw, 2U));
                if (ce.col == 0U) {
                    const size_t r_side = tbl_rtl ? kBR : kBL;
                    if (tbl_rtl) e_right = resolve_winning_edge(e_right, make_edge(*rb_top, r_side, r_bw, 2U));
                    else e_left = resolve_winning_edge(e_left, make_edge(*rb_top, r_side, r_bw, 2U));
                }
                if (ce.col + ce.colspan >= num_cols) {
                    const size_t r_side = tbl_rtl ? kBL : kBR;
                    if (tbl_rtl) e_left = resolve_winning_edge(e_left, make_edge(*rb_top, r_side, r_bw, 2U));
                    else e_right = resolve_winning_edge(e_right, make_edge(*rb_top, r_side, r_bw, 2U));
                }
            }
            if (rb_bot != nullptr) {
                const GravityEdgeSizes r_bw = resolve_edges_px(rb_bot->style.border_width, content_width);
                e_bot = resolve_winning_edge(e_bot, make_edge(*rb_bot, kBB, r_bw, 2U));
            }
            const BoxRecord* rgb_top =
                rows[ce.row].rowgroup_box != GRAVITY_BOX_INVALID
                    ? &tree->boxes[rows[ce.row].rowgroup_box]
                    : nullptr;
            const BoxRecord* rgb_bot =
                rows[bot_r].rowgroup_box != GRAVITY_BOX_INVALID
                    ? &tree->boxes[rows[bot_r].rowgroup_box]
                    : nullptr;
            if (rgb_top != nullptr) {
                const GravityEdgeSizes rg_bw = resolve_edges_px(rgb_top->style.border_width, content_width);
                if (ce.row == 0U || rows[ce.row - 1U].group_id != rows[ce.row].group_id) {
                    e_top = resolve_winning_edge(e_top, make_edge(*rgb_top, kBT, rg_bw, 1U));
                }
                if (ce.col == 0U) {
                    const size_t rg_side = tbl_rtl ? kBR : kBL;
                    if (tbl_rtl) e_right = resolve_winning_edge(e_right, make_edge(*rgb_top, rg_side, rg_bw, 1U));
                    else e_left = resolve_winning_edge(e_left, make_edge(*rgb_top, rg_side, rg_bw, 1U));
                }
                if (ce.col + ce.colspan >= num_cols) {
                    const size_t rg_side = tbl_rtl ? kBL : kBR;
                    if (tbl_rtl) e_left = resolve_winning_edge(e_left, make_edge(*rgb_top, rg_side, rg_bw, 1U));
                    else e_right = resolve_winning_edge(e_right, make_edge(*rgb_top, rg_side, rg_bw, 1U));
                }
            }
            if (rgb_bot != nullptr &&
                (bot_r + 1U >= num_rows || rows[bot_r + 1U].group_id != rows[bot_r].group_id)) {
                const GravityEdgeSizes rg_bw = resolve_edges_px(rgb_bot->style.border_width, content_width);
                e_bot = resolve_winning_edge(e_bot, make_edge(*rgb_bot, kBB, rg_bw, 1U));
            }

            if (ce.col == 0U) {
                const CollapsedEdge te = make_edge(tree->boxes[container], tbl_rtl ? kBR : kBL, tbl_brd, 0U);
                if (tbl_rtl) {
                    e_right = resolve_winning_edge(e_right, te);
                    record_outer(kBR, e_right);
                } else {
                    e_left = resolve_winning_edge(e_left, te);
                    record_outer(kBL, e_left);
                }
            } else {
                const size_t ni = grid_map[ce.row * num_cols + (ce.col - 1U)];
                if (ni != kInvalidCellIdx && ni != ci) {
                    const CollapsedEdge ne = make_edge(tree->boxes[cells[ni].box], tbl_rtl ? kBL : kBR, orig_bw[ni], 3U);
                    if (tbl_rtl) e_right = resolve_winning_edge(ne, e_right);
                    else e_left = resolve_winning_edge(ne, e_left);
                }
            }

            if (ce.col + ce.colspan >= num_cols) {
                const CollapsedEdge te = make_edge(tree->boxes[container], tbl_rtl ? kBL : kBR, tbl_brd, 0U);
                if (tbl_rtl) {
                    e_left = resolve_winning_edge(e_left, te);
                    record_outer(kBL, e_left);
                } else {
                    e_right = resolve_winning_edge(e_right, te);
                    record_outer(kBR, e_right);
                }
            } else {
                const size_t ni = grid_map[ce.row * num_cols + (ce.col + ce.colspan)];
                if (ni != kInvalidCellIdx && ni != ci) {
                    const CollapsedEdge ne = make_edge(tree->boxes[cells[ni].box], tbl_rtl ? kBR : kBL, orig_bw[ni], 3U);
                    if (tbl_rtl) e_left = resolve_winning_edge(e_left, ne);
                    else e_right = resolve_winning_edge(e_right, ne);
                }
            }

            if (ce.row == 0U) {
                e_top = resolve_winning_edge(e_top, make_edge(tree->boxes[container], kBT, tbl_brd, 0U));
                record_outer(kBT, e_top);
            } else {
                const BoxRecord* prev_rb =
                    rows[ce.row - 1U].row_box != GRAVITY_BOX_INVALID
                        ? &tree->boxes[rows[ce.row - 1U].row_box]
                        : nullptr;
                if (prev_rb != nullptr) {
                    const GravityEdgeSizes pr_bw = resolve_edges_px(prev_rb->style.border_width, content_width);
                    e_top = resolve_winning_edge(make_edge(*prev_rb, kBB, pr_bw, 2U), e_top);
                }
                const BoxRecord* prev_rgb =
                    (rows[ce.row - 1U].group_id != rows[ce.row].group_id &&
                     rows[ce.row - 1U].rowgroup_box != GRAVITY_BOX_INVALID)
                        ? &tree->boxes[rows[ce.row - 1U].rowgroup_box]
                        : nullptr;
                if (prev_rgb != nullptr) {
                    const GravityEdgeSizes prg_bw = resolve_edges_px(prev_rgb->style.border_width, content_width);
                    e_top = resolve_winning_edge(make_edge(*prev_rgb, kBB, prg_bw, 1U), e_top);
                }
                const size_t ni = grid_map[(ce.row - 1U) * num_cols + ce.col];
                if (ni != kInvalidCellIdx && ni != ci) {
                    e_top = resolve_winning_edge(make_edge(tree->boxes[cells[ni].box], kBB, orig_bw[ni], 3U), e_top);
                }
            }

            if (ce.row + ce.rowspan >= num_rows) {
                e_bot = resolve_winning_edge(e_bot, make_edge(tree->boxes[container], kBB, tbl_brd, 0U));
                record_outer(kBB, e_bot);
            } else {
                const size_t next_r = ce.row + ce.rowspan;
                const BoxRecord* next_rb =
                    rows[next_r].row_box != GRAVITY_BOX_INVALID
                        ? &tree->boxes[rows[next_r].row_box]
                        : nullptr;
                if (next_rb != nullptr) {
                    const GravityEdgeSizes nr_bw = resolve_edges_px(next_rb->style.border_width, content_width);
                    e_bot = resolve_winning_edge(e_bot, make_edge(*next_rb, kBT, nr_bw, 2U));
                }
                const BoxRecord* next_rgb =
                    (rows[next_r].group_id != rows[bot_r].group_id &&
                     rows[next_r].rowgroup_box != GRAVITY_BOX_INVALID)
                        ? &tree->boxes[rows[next_r].rowgroup_box]
                        : nullptr;
                if (next_rgb != nullptr) {
                    const GravityEdgeSizes nrg_bw = resolve_edges_px(next_rgb->style.border_width, content_width);
                    e_bot = resolve_winning_edge(e_bot, make_edge(*next_rgb, kBT, nrg_bw, 1U));
                }
                const size_t ni = grid_map[next_r * num_cols + ce.col];
                if (ni != kInvalidCellIdx && ni != ci) {
                    e_bot = resolve_winning_edge(e_bot, make_edge(tree->boxes[cells[ni].box], kBT, orig_bw[ni], 3U));
                }
            }

            auto half_edge = [](CollapsedEdge e) noexcept -> CollapsedEdge {
                if (e.style == GRAVITY_BORDER_HIDDEN || e.style == GRAVITY_BORDER_NONE) {
                    e.style = GRAVITY_BORDER_NONE;
                    e.width = 0.0F;
                } else {
                    e.width *= kHalfBorder;
                }
                return e;
            };
            cell_edges[ci * 4U + kBT] = half_edge(e_top);
            cell_edges[ci * 4U + kBR] = half_edge(e_right);
            cell_edges[ci * 4U + kBB] = half_edge(e_bot);
            cell_edges[ci * 4U + kBL] = half_edge(e_left);
        }

        auto outer_owned_by_table = [&](size_t side) noexcept -> bool {
            return tbl_outer_set[side] && tbl_outer_uniform[side] &&
                   tbl_outer_half[side].origin_prio == 0U &&
                   tbl_outer_half[side].style != GRAVITY_BORDER_NONE &&
                   tbl_outer_half[side].style != GRAVITY_BORDER_HIDDEN &&
                   tbl_outer_half[side].width > kTableEps;
        };
        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            const TableCellEntry& ce = cells[ci];
            if (ce.row == 0U && outer_owned_by_table(kBT)) {
                cell_edges[ci * 4U + kBT] = CollapsedEdge{GRAVITY_BORDER_NONE, 0.0F, {}, 0U};
            }
            if (ce.row + ce.rowspan >= num_rows && outer_owned_by_table(kBB)) {
                cell_edges[ci * 4U + kBB] = CollapsedEdge{GRAVITY_BORDER_NONE, 0.0F, {}, 0U};
            }
            const bool touches_left = tbl_rtl ? (ce.col + ce.colspan >= num_cols) : (ce.col == 0U);
            const bool touches_right = tbl_rtl ? (ce.col == 0U) : (ce.col + ce.colspan >= num_cols);
            if (touches_left && outer_owned_by_table(kBL)) {
                cell_edges[ci * 4U + kBL] = CollapsedEdge{GRAVITY_BORDER_NONE, 0.0F, {}, 0U};
            }
            if (touches_right && outer_owned_by_table(kBR)) {
                cell_edges[ci * 4U + kBR] = CollapsedEdge{GRAVITY_BORDER_NONE, 0.0F, {}, 0U};
            }
        }

        BoxRecord& mut_t = tree->boxes[container];
        const GravityEdgeSizes old_tbl_b = mut_t.border;
        auto apply_tbl_edge = [&](CollapsedEdge e, bool is_set, bool keep_full, GravityCssLength& lw,
                                  GravityCssBorderStyle& ls, GravityCssColor& lc, float& out_b) {
            if (!is_set) {
                out_b = 0.0F;
                ls = GRAVITY_BORDER_NONE;
                lw = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
                return;
            }
            const float bw = (e.style == GRAVITY_BORDER_NONE || e.style == GRAVITY_BORDER_HIDDEN)
                                 ? 0.0F
                                 : (keep_full ? e.width : (e.width * kHalfBorder));
            out_b = bw;
            ls = (bw > 0.0F) ? e.style : GRAVITY_BORDER_NONE;
            lc = e.color;
            lw = GravityCssLength{GRAVITY_LEN_PX, bw, 0.0F};
        };
        apply_tbl_edge(tbl_outer_half[kBT], tbl_outer_set[kBT], outer_owned_by_table(kBT),
                       mut_t.style.border_width.top, mut_t.style.border_style[kBT],
                       mut_t.style.border_top_color, mut_t.border.top);
        apply_tbl_edge(tbl_outer_half[kBR], tbl_outer_set[kBR], outer_owned_by_table(kBR),
                       mut_t.style.border_width.right, mut_t.style.border_style[kBR],
                       mut_t.style.border_right_color, mut_t.border.right);
        apply_tbl_edge(tbl_outer_half[kBB], tbl_outer_set[kBB], outer_owned_by_table(kBB),
                       mut_t.style.border_width.bottom, mut_t.style.border_style[kBB],
                       mut_t.style.border_bottom_color, mut_t.border.bottom);
        apply_tbl_edge(tbl_outer_half[kBL], tbl_outer_set[kBL], outer_owned_by_table(kBL),
                       mut_t.style.border_width.left, mut_t.style.border_style[kBL],
                       mut_t.style.border_left_color, mut_t.border.left);
        mut_t.content_box.x += (mut_t.border.left - old_tbl_b.left);
        mut_t.content_box.y += (mut_t.border.top - old_tbl_b.top);
        if (has_definite_width && mut_t.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            content_width = std::max(
                kZeroPx, content_width + (old_tbl_b.left + old_tbl_b.right) -
                             (mut_t.border.left + mut_t.border.right));
            mut_t.content_box.width = content_width;
        }
        if (has_definite_height && mut_t.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            content_height = std::max(
                kZeroPx, content_height + (old_tbl_b.top + old_tbl_b.bottom) -
                             (mut_t.border.top + mut_t.border.bottom));
        }
        for (size_t ci = 0U; ci < cells.size(); ++ci) {
            BoxRecord& cb = tree->boxes[cells[ci].box];
            cb.style.margin = {};
            const CollapsedEdge& et = cell_edges[ci * 4U + 0U];
            const CollapsedEdge& er = cell_edges[ci * 4U + 1U];
            const CollapsedEdge& eb = cell_edges[ci * 4U + 2U];
            const CollapsedEdge& el = cell_edges[ci * 4U + 3U];
            cb.style.border_width.top = GravityCssLength{GRAVITY_LEN_PX, et.width, kZeroPx};
            cb.style.border_width.right = GravityCssLength{GRAVITY_LEN_PX, er.width, kZeroPx};
            cb.style.border_width.bottom = GravityCssLength{GRAVITY_LEN_PX, eb.width, kZeroPx};
            cb.style.border_width.left = GravityCssLength{GRAVITY_LEN_PX, el.width, kZeroPx};
            cb.style.border_style[0] = et.style;
            cb.style.border_style[1] = er.style;
            cb.style.border_style[2] = eb.style;
            cb.style.border_style[3] = el.style;
            cb.style.border_top_color = et.color;
            cb.style.border_right_color = er.color;
            cb.style.border_bottom_color = eb.color;
            cb.style.border_left_color = el.color;
        }
    }

    if (!cells.empty()) {
        const bool fixed_layout =
            has_definite_width && (tree->boxes[container].style.table_layout == GRAVITY_TABLE_LAYOUT_FIXED);
        populate_table_cell_sizes(tree, styles, opts, false, fixed_layout, content_width, cells);
    }

    std::vector<float> col_widths;
    float total_h_spacing = kZeroPx;
    if (num_cols > 0U && num_rows > 0U) {
        total_h_spacing = h_gap * static_cast<float>(num_cols + 1U);
        const float avail_w = std::max(kZeroPx, content_width - total_h_spacing);
        solve_column_widths(tree->boxes[container], cells, col_hints, num_cols, avail_w,
                            !has_definite_width, col_widths);
        if (has_definite_width && !col_widths.empty()) {
            double col_sum_d = 0.0;
            for (const float cw : col_widths) col_sum_d += static_cast<double>(cw);
            const double diff_d = static_cast<double>(avail_w) - col_sum_d;
            if (std::fabs(diff_d) <= 0.05 && std::fabs(diff_d) > 0.0) {
                col_widths.back() = std::max(kZeroPx, static_cast<float>(static_cast<double>(col_widths.back()) + diff_d));
            }
        }
        float used_table_w = total_h_spacing;
        for (const float cw : col_widths) used_table_w += cw;
        if (!has_definite_width) {
            const BoxRecord& tb_chk = tree->boxes[container];
            const float tbl_h_chk =
                tb_chk.padding.left + tb_chk.padding.right + tb_chk.border.left + tb_chk.border.right;
            float max_cap_w = used_table_w;
            for (const GravityBoxId cap : captions) {
                const IntrinsicSizes ci = compute_intrinsic_sizes(tree, cap, opts);
                max_cap_w = std::max(max_cap_w, std::max(kZeroPx, ci.max_content_width - tbl_h_chk));
            }
            const BoxRecord& tb_ro = tree->boxes[container];
            const float clamped_w = clamp_dimension_box(
                tree, container, true, std::min(content_width, max_cap_w),
                tb_ro.style.min_width, tb_ro.style.max_width, content_width, nullptr);
            tree->boxes[container].content_box.width = clamped_w;
            if (std::fabs(clamped_w - used_table_w) > kTableEps && used_table_w > total_h_spacing) {
                const float target_cols_w = std::max(kZeroPx, clamped_w - total_h_spacing);
                const float cur_cols_w = used_table_w - total_h_spacing;
                const float scale = cur_cols_w > kTableEps ? (target_cols_w / cur_cols_w) : 1.0F;
                for (float& cw : col_widths) cw *= scale;
            }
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
    const float tbl_h_chrome =
        tbl_ref.padding.left + tbl_ref.padding.right + tbl_ref.border.left + tbl_ref.border.right;
    const float cap_box_x = tbl_ref.content_box.x - tbl_ref.padding.left - tbl_ref.border.left;
    const float cap_avail_w = tbl_ref.content_box.width + tbl_h_chrome;
    const float tbl_outer_top_y = tbl_ref.content_box.y - tbl_ref.padding.top - tbl_ref.border.top;
    float top_cap_y = tbl_outer_top_y;
    for (const GravityBoxId cap : top_captions) {
        BoxRecord& cap_b = tree->boxes[cap];
        const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
        cap_b.content_box.x = cap_box_x + cm.left;
        cap_b.content_box.y = top_cap_y + cm.top;
        layout_box_node(tree, styles, cap, cap_avail_w, content_height, true, opts, depth + 1U);
        top_cap_y += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
    }
    const float top_caps_h = std::max(kZeroPx, top_cap_y - tbl_outer_top_y);
    const float grid_content_y = tree->boxes[container].content_box.y + top_caps_h;

    if (num_cols == 0U || num_rows == 0U) {
        const float pct_h_basis = (container_content_height > 0.0F) ? container_content_height : kZeroPx;
        const float raw_grid_h = has_definite_height ? content_height : kZeroPx;
        const float grid_h = clamp_dimension_box(tree, container, false, raw_grid_h, tbox.style.min_height,
                                                 tbox.style.max_height, pct_h_basis, nullptr);
        float bot_cap_y = grid_content_y + grid_h + tbl_ref.padding.bottom + tbl_ref.border.bottom;
        const float bot_start_y = bot_cap_y;
        for (const GravityBoxId cap : bot_captions) {
            BoxRecord& cap_b = tree->boxes[cap];
            const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
            cap_b.content_box.x = cap_box_x + cm.left;
            cap_b.content_box.y = bot_cap_y + cm.top;
            layout_box_node(tree, styles, cap, cap_avail_w, content_height, true, opts, depth + 1U);
            bot_cap_y += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
        }
        const float bot_caps_h = std::max(kZeroPx, bot_cap_y - bot_start_y);
        out_used_height = top_caps_h + grid_h + bot_caps_h;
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
            rx -= col_widths[c];
            col_x[c] = rx;
            rx -= h_gap;
        }
    } else {
        for (size_t c = 1U; c < num_cols; ++c) {
            col_x[c] = col_x[c - 1U] + col_widths[c - 1U] + h_gap;
        }
    }

    std::vector<float> row_heights(num_rows, kZeroPx);
    std::vector<float> cell_span_w(cells.size(), kZeroPx);
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        TableCellEntry& ce = cells[ci];
        float span_w = h_gap * static_cast<float>(ce.colspan > 0U ? ce.colspan - 1U : 0U);
        for (size_t c = ce.col; c < ce.col + ce.colspan && c < num_cols; ++c) {
            span_w += col_widths[c];
        }
        cell_span_w[ci] = span_w;
        BoxRecord& cb = tree->boxes[ce.box];
        cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
        const GravityCssLength saved_w = cb.style.width;
        const GravityCssLength saved_max_w = cb.style.max_width;
        const GravityCssBoxSizing saved_bs = cb.style.box_sizing;
        const GravityEdgeSizes c_pad = resolve_edges_px(cb.style.padding, span_w);
        const GravityEdgeSizes c_brd = resolve_edges_px(cb.style.border_width, span_w);
        const float c_h_chrome = c_pad.left + c_pad.right + c_brd.left + c_brd.right;
        const float pass1_w = (saved_bs == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? span_w
                                  : std::max(kZeroPx, span_w - c_h_chrome);
        cb.style.width = GravityCssLength{GRAVITY_LEN_PX, pass1_w, kZeroPx};
        cb.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, kZeroPx, kZeroPx};

        /* During Pass-1 intrinsic row height, %-height overflow-restricted children collapse to 0 */
        struct SavedChildHeight {
            GravityBoxId bid = GRAVITY_BOX_INVALID;
            GravityCssLength height{};
        };
        std::vector<SavedChildHeight> suppressed_children;
        if (cb.style.height.unit == GRAVITY_LEN_AUTO || cb.style.height.unit == GRAVITY_LEN_NONE) {
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                BoxRecord& chb = tree->boxes[ch];
                if (is_out_of_flow(chb) || chb.kind == GRAVITY_BOX_TEXT) continue;
                if ((chb.style.height.unit == GRAVITY_LEN_PERCENT ||
                     chb.style.height.unit == GRAVITY_LEN_CALC) &&
                    chb.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) {
                    suppressed_children.push_back(SavedChildHeight{ch, chb.style.height});
                    chb.style.height = GravityCssLength{GRAVITY_LEN_PX, kZeroPx, kZeroPx};
                }
            }
        }
        layout_box_node(tree, styles, ce.box, span_w, content_height, true, opts, depth + 1U);
        for (const SavedChildHeight& sc : suppressed_children) {
            tree->boxes[sc.bid].style.height = sc.height;
        }
        tree->boxes[ce.box].style.width = saved_w;
        tree->boxes[ce.box].style.max_width = saved_max_w;
        tree->boxes[ce.box].style.box_sizing = saved_bs;

        if (ce.rowspan == 1U && !row_collapsed[ce.row]) {
            row_heights[ce.row] = std::max(row_heights[ce.row], tree->boxes[ce.box].border_box.height);
        }
    }

    /* Distribute height excess from multi-row rowspan cells across their final non-collapsed spanned row */
    for (const TableCellEntry& ce : cells) {
        if (ce.rowspan <= 1U) continue;
        float span_h = v_gap * static_cast<float>(ce.rowspan - 1U);
        size_t target_r = SIZE_MAX;
        size_t visible_cnt = 0U;
        for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
            span_h += row_heights[r];
            if (!row_collapsed[r]) {
                target_r = r;
                ++visible_cnt;
            }
        }
        const float cell_h = tree->boxes[ce.box].border_box.height;
        if (target_r != SIZE_MAX && visible_cnt == ce.rowspan && cell_h > span_h) {
            row_heights[target_r] += (cell_h - span_h);
        }
    }

    size_t visible_row_cnt = 0U;
    for (size_t r = 0U; r < num_rows; ++r) {
        if (row_collapsed[r]) {
            row_heights[r] = kZeroPx;
        } else {
            ++visible_row_cnt;
        }
    }

    /* Distribute extra explicit/min-height table budget proportionally across visible rows */
    {
        float rows_sum = (visible_row_cnt > 0U)
                             ? (v_gap * static_cast<float>(visible_row_cnt + 1U))
                             : kZeroPx;
        for (size_t r = 0U; r < num_rows; ++r) {
            if (!row_collapsed[r]) rows_sum += row_heights[r];
        }
        const float pct_h_basis =
            (container_content_height > 0.0F) ? container_content_height : kZeroPx;
        const float raw_target_h =
            has_definite_height ? std::max(rows_sum, content_height) : rows_sum;
        const float clamped_tbl_h = clamp_dimension_box(
            tree, container, false, raw_target_h, tbox.style.min_height, tbox.style.max_height,
            pct_h_basis, nullptr);
        const float desired_tbl_h = std::max(rows_sum, clamped_tbl_h);
        if (desired_tbl_h > rows_sum + kTableEps && visible_row_cnt > 0U) {
            const float add_each = (desired_tbl_h - rows_sum) / static_cast<float>(visible_row_cnt);
            for (size_t r = 0U; r < num_rows; ++r) {
                if (!row_collapsed[r]) row_heights[r] += add_each;
            }
        }
    }

    std::vector<float> row_y(num_rows, grid_content_y + v_gap);
    float cur_ry = grid_content_y + (visible_row_cnt > 0U ? v_gap : kZeroPx);
    for (size_t r = 0U; r < num_rows; ++r) {
        row_y[r] = cur_ry;
        if (!row_collapsed[r]) {
            cur_ry += row_heights[r] + v_gap;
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
    const float grid_rows_bot = row_y.back() + row_heights.back();
    const float grid_rows_h = std::max(kZeroPx, grid_rows_bot - grid_rows_top);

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

    const float grid_content_h = std::max(kZeroPx, cur_ry - grid_content_y);
    const float tbl_cb_w = tree->boxes[container].content_box.width;
    const float tbl_cb_h = has_definite_height ? content_height : 0.0F;

    /* Re-layout stretched cells for % child heights and shift to final (col_x, row_y) + rel offset */
    for (size_t ci = 0U; ci < cells.size(); ++ci) {
        const TableCellEntry& ce = cells[ci];
        BoxRecord& cb = tree->boxes[ce.box];
        size_t span_vis = 0U;
        bool has_collapsed_in_span = false;
        float target_h = 0.0F;
        for (size_t r = ce.row; r < ce.row + ce.rowspan && r < num_rows; ++r) {
            if (row_collapsed[r]) {
                has_collapsed_in_span = true;
            } else {
                ++span_vis;
                target_h += row_heights[r];
            }
        }
        if (span_vis > 1U) target_h += v_gap * static_cast<float>(span_vis - 1U);
        if (span_vis == 0U) {
            cb.style.visibility = GRAVITY_VISIBILITY_COLLAPSE;
            target_h = kZeroPx;
        }
        if (!has_collapsed_in_span && target_h > cb.border_box.height + 0.1F) {
            const GravityCssLength saved_w = cb.style.width;
            const GravityCssLength saved_max_w = cb.style.max_width;
            const GravityCssLength saved_h = cb.style.height;
            const GravityCssBoxSizing saved_bs = cb.style.box_sizing;
            const float c_h_chrome = cb.padding.left + cb.padding.right + cb.border.left + cb.border.right;
            const float c_v_chrome = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
            const float pass2_w = (saved_bs == GRAVITY_BOX_SIZING_BORDER_BOX)
                                      ? cell_span_w[ci]
                                      : std::max(kZeroPx, cell_span_w[ci] - c_h_chrome);
            const float pass2_h = (saved_bs == GRAVITY_BOX_SIZING_BORDER_BOX)
                                      ? target_h
                                      : std::max(kZeroPx, target_h - c_v_chrome);
            cb.style.width = GravityCssLength{GRAVITY_LEN_PX, pass2_w, kZeroPx};
            cb.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, kZeroPx, kZeroPx};
            cb.style.height = GravityCssLength{GRAVITY_LEN_PX, pass2_h, kZeroPx};
            cb.content_box = GravityRect{kZeroPx, kZeroPx, kZeroPx, kZeroPx};
            layout_box_node(tree, styles, ce.box, cell_span_w[ci], target_h, true, opts, depth + 1U);
            tree->boxes[ce.box].style.width = saved_w;
            tree->boxes[ce.box].style.max_width = saved_max_w;
            tree->boxes[ce.box].style.height = saved_h;
            tree->boxes[ce.box].style.box_sizing = saved_bs;
        }
        const float v_chrome = cb.padding.top + cb.padding.bottom + cb.border.top + cb.border.bottom;
        if (has_collapsed_in_span) {
            cb.content_box.height = std::max(kZeroPx, target_h - v_chrome);
            cb.style.overflow_y = GRAVITY_OVERFLOW_HIDDEN;
        } else {
            cb.content_box.height = std::max(cb.content_box.height, std::max(kZeroPx, target_h - v_chrome));
        }
        update_border_box_from_content(cb);

        float cell_rel_dx = 0.0F;
        float cell_rel_dy = 0.0F;
        compute_relative_inset_offset(tree, ce.box, tbl_cb_w, tbl_cb_h, tbl_rtl, cell_rel_dx,
                                      cell_rel_dy);
        const float cell_left_x = tbl_rtl
                                      ? col_x[std::min(num_cols - 1U, ce.col + ce.colspan - 1U)]
                                      : col_x[ce.col];
        shift_box_subtree(tree, ce.box, (cell_left_x + cell_rel_dx) - cb.border_box.x,
                          (row_y[ce.row] + cell_rel_dy) - cb.border_box.y);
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
        const GravityEdgeSizes cm = resolve_edges_px(cap_b.style.margin, cap_avail_w);
        cap_b.content_box.x = cap_box_x + cm.left;
        cap_b.content_box.y = bot_cap_y + cm.top;
        layout_box_node(tree, styles, cap, cap_avail_w, content_height, true, opts, depth + 1U);
        bot_cap_y += tree->boxes[cap].border_box.height + cm.top + cm.bottom;
    }
    const float bot_caps_h = std::max(kZeroPx, bot_cap_y - bot_start_y);

    out_used_height = top_caps_h + grid_content_h + bot_caps_h;
}

} /* namespace gravity::layout_internal */
