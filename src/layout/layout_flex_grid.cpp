#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kEps = 1e-4F;
constexpr float kInfinitySize = 1e9F;
constexpr std::string_view kAttrContentEditable = "contenteditable";
constexpr std::string_view kAttrValueFalse = "false";

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0U; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + ('a' - 'A')) : ca;
        const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + ('a' - 'A')) : cb;
        if (la != lb) return false;
    }
    return true;
}

bool has_contenteditable_attr(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom ca =
        gravity_atom_lookup(atoms, kAttrContentEditable.data(), kAttrContentEditable.size());
    if (ca == GRAVITY_ATOM_INVALID) return false;
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, ca, &val)) return false;
    if (val.data == nullptr || val.length == 0U) return true;
    return !ascii_iequals(std::string_view(val.data, val.length), kAttrValueFalse);
}

bool is_physical_axis_reversed(GravityCssWritingMode wm,
                               GravityCssDirection dir,
                               bool horizontal_axis) noexcept {
    const bool rtl = (dir == GRAVITY_DIRECTION_RTL);
    const bool vert = is_vertical_writing_mode(wm);
    if (horizontal_axis) {
        return vert ? is_vertical_rl_order(wm) : rtl;
    }
    return vert ? ((wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl) : false;
}

bool has_pct_height_subtree(const GravityLayoutTree* tree, GravityBoxId root) noexcept {
    if (tree == nullptr || root == GRAVITY_BOX_INVALID || root >= tree->boxes.size()) return false;
    const BoxRecord& r = tree->boxes[root];
    if (r.kind == GRAVITY_BOX_FLEX || r.kind == GRAVITY_BOX_GRID) return true;
    std::vector<GravityBoxId> stk;
    stk.push_back(root);
    while (!stk.empty()) {
        const GravityBoxId bid = stk.back();
        stk.pop_back();
        if (bid == GRAVITY_BOX_INVALID || bid >= tree->boxes.size()) continue;
        const BoxRecord& br = tree->boxes[bid];
        if (bid != root) {
            auto has_pct_dim = [](GravityCssLength l) noexcept -> bool {
                return l.unit == GRAVITY_LEN_PERCENT ||
                       (l.unit == GRAVITY_LEN_CALC && std::fabs(l.percent) > kEps);
            };
            if (has_pct_dim(br.style.height) || has_pct_dim(br.style.min_height) ||
                has_pct_dim(br.style.max_height) || has_pct_dim(br.style.flex_basis)) {
                return true;
            }
        }
        for (GravityBoxId ch = br.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            stk.push_back(ch);
        }
    }
    return false;
}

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
    float content_cross_chrome = 0.0F;
    float grow = 0.0F;
    float shrink = 1.0F;
    float strut_cross = 0.0F;
    GravityEdgeSizes outer_margin{};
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
                          bool is_safe,
                          float free_space,
                          size_t count,
                          float gap,
                          float& out_initial_offset,
                          float& out_step_gap) noexcept {
    out_initial_offset = 0.0F;
    out_step_gap = gap;
    if (count == 0U || std::fabs(free_space) <= 0.0F) return;
    if (free_space < 0.0F) {
        /* CSS Box Alignment 3 §5.1 / §5.3: safe overflow or distributed fallbacks clamp to start (0). */
        if (is_safe || align == GRAVITY_ALIGN_STRETCH ||
            align == GRAVITY_ALIGN_SPACE_BETWEEN ||
            align == GRAVITY_ALIGN_SPACE_AROUND ||
            align == GRAVITY_ALIGN_SPACE_EVENLY) {
            return;
        }
        if (align == GRAVITY_ALIGN_FLEX_END) {
            out_initial_offset = free_space;
        } else if (align == GRAVITY_ALIGN_CENTER) {
            out_initial_offset = free_space * kHalf;
        }
        return;
    }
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
        const float eff_max = std::max(it.min_main, it.max_main);
        it.target_main = std::clamp(it.base_main, it.min_main, eff_max);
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
            const float eff_max = std::max(it.min_main, it.max_main);
            const float clamped = std::clamp(it.target_main, it.min_main, eff_max);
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
    int32_t explicit_col_offset = 0;
    int32_t explicit_row_offset = 0;
    size_t explicit_col_count = 0U;
    size_t explicit_row_count = 0U;
    bool col_auto_fill = false;
    bool col_auto_fit = false;
    bool subgrid_cols_active = false;
    bool subgrid_rows_active = false;
    float col_gap = 0.0F;
    float row_gap = 0.0F;
};

bool is_fit_content_track(const GridTrackSpec& tr) noexcept {
    return !tr.is_minmax && tr.min_len.unit == GRAVITY_LEN_FIT_CONTENT &&
           tr.max_len.unit != GRAVITY_LEN_FIT_CONTENT;
}

GravityCssLength effective_min_len(const GridTrackSpec& tr) noexcept {
    return is_fit_content_track(tr) ? GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F} : tr.min_len;
}

GravityCssLength effective_max_len(const GridTrackSpec& tr) noexcept {
    if (is_fit_content_track(tr)) return GravityCssLength{GRAVITY_LEN_MAX_CONTENT, 0.0F, 0.0F};
    return tr.is_minmax ? tr.max_len : tr.min_len;
}

float eval_track_min_px(const GridTrackSpec& tr, float avail_px, float intr_min, float intr_max) noexcept {
    const GravityCssLength l = effective_min_len(tr);
    if (l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC) {
        return resolve_length_px(l, avail_px, 0.0F);
    }
    if (l.unit == GRAVITY_LEN_MIN_CONTENT) return intr_min;
    if (l.unit == GRAVITY_LEN_MAX_CONTENT) return intr_max;
    if (l.unit == GRAVITY_LEN_AUTO) return intr_min;
    return 0.0F;
}

float eval_track_max_px(const GridTrackSpec& tr, float avail_px, float intr_min, float intr_max) noexcept {
    const GravityCssLength l = effective_max_len(tr);
    if (l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC) {
        return resolve_length_px(l, avail_px, 0.0F);
    }
    if (l.unit == GRAVITY_LEN_MIN_CONTENT) return intr_min;
    if (l.unit == GRAVITY_LEN_MAX_CONTENT || l.unit == GRAVITY_LEN_AUTO) {
        if (is_fit_content_track(tr)) {
            const float cap = std::max(0.0F, resolve_length_px(tr.max_len, avail_px, kInfinitySize));
            return std::max(intr_min, std::min(intr_max, cap));
        }
        return intr_max;
    }
    if (l.unit == GRAVITY_LEN_FR) return kInfinitySize;
    return intr_max;
}

float track_fr(const GridTrackSpec& tr) noexcept {
    const GravityCssLength l = effective_max_len(tr);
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

    const auto sgit = tree->subgrid_overrides.find(container);
    const SubgridAxisOverride* sg_ov = (sgit != tree->subgrid_overrides.end()) ? &sgit->second : nullptr;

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

    if (cex != nullptr && cex->grid_is_subgrid_cols && sg_ov != nullptr && sg_ov->has_cols &&
        !sg_ov->col_widths.empty()) {
        out_model.subgrid_cols_active = true;
        if (cbox.style.column_gap.unit == GRAVITY_LEN_NONE && sg_ov->has_col_gap) {
            out_model.col_gap = sg_ov->col_gap;
        }
        for (const float w : sg_ov->col_widths) {
            const GravityCssLength fl{GRAVITY_LEN_PX, std::max(0.0F, w), 0.0F};
            out_model.cols.push_back(GridTrackSpec{fl, fl, false});
        }
    } else {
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
    }
    if (cex != nullptr && cex->grid_is_subgrid_rows && sg_ov != nullptr && sg_ov->has_rows &&
        !sg_ov->row_heights.empty()) {
        out_model.subgrid_rows_active = true;
        if (cbox.style.row_gap.unit == GRAVITY_LEN_NONE && sg_ov->has_row_gap) {
            out_model.row_gap = sg_ov->row_gap;
        }
        for (const float h : sg_ov->row_heights) {
            const GravityCssLength fl{GRAVITY_LEN_PX, std::max(0.0F, h), 0.0F};
            out_model.rows.push_back(GridTrackSpec{fl, fl, false});
        }
    } else {
        if (cex != nullptr && cex->grid_is_subgrid_rows && sg_ov != nullptr && sg_ov->has_row_gap &&
            cbox.style.row_gap.unit == GRAVITY_LEN_NONE) {
            out_model.row_gap = sg_ov->row_gap;
        }
        for (size_t r = 0U; r < tmpl_row_count; ++r) {
            out_model.rows.push_back(GridTrackSpec{tmpl_rows[r].min_size, tmpl_rows[r].max_size, tmpl_rows[r].is_minmax});
        }
    }

    const size_t raw_explicit_col_count = out_model.cols.size();
    const size_t raw_explicit_row_count = out_model.rows.size();
    out_model.explicit_col_count = raw_explicit_col_count;
    out_model.explicit_row_count = raw_explicit_row_count;
    const size_t explicit_cols = std::max<size_t>(1U, raw_explicit_col_count);
    const size_t explicit_rows = std::max<size_t>(1U, raw_explicit_row_count);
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
    std::stable_sort(children.begin(), children.end(), [&](GravityBoxId a, GravityBoxId b) {
        return tree->boxes[a].style.order < tree->boxes[b].style.order;
    });

    auto resolve_signed_span_and_start = [](int32_t raw_start, int32_t raw_end, bool end_is_span,
                                            size_t raw_explicit_count, int32_t& out_start,
                                            size_t& out_span, bool& has_explicit_start) {
        /* CSS Grid §8.1: negative lines count backward from explicit grid end line (raw_count + 1) */
        const int32_t line_end = static_cast<int32_t>(raw_explicit_count) + 1;
        has_explicit_start = (raw_start > 0 || raw_start < 0);
        int32_t s_line = raw_start;
        if (s_line < 0) s_line = line_end + s_line + 1;

        out_span = 1U;
        if (end_is_span && raw_end < 0) {
            out_span = static_cast<size_t>(-raw_end);
            out_start = has_explicit_start ? (s_line - 1) : 0;
        } else if (raw_end != 0) {
            int32_t e_line = raw_end;
            if (e_line < 0) e_line = line_end + e_line + 1;
            if (has_explicit_start) {
                if (e_line > s_line) {
                    out_start = s_line - 1;
                    out_span = static_cast<size_t>(e_line - s_line);
                } else if (e_line < s_line) {
                    out_start = e_line - 1;
                    out_span = static_cast<size_t>(s_line - e_line);
                } else {
                    out_start = s_line - 1;
                    out_span = 1U;
                }
            } else {
                out_start = e_line - 2;
                has_explicit_start = true;
            }
        } else {
            out_start = has_explicit_start ? (s_line - 1) : 0;
        }
        out_span = std::max<size_t>(1U, out_span);
    };

    struct PendingItemPlacement {
        GravityBoxId box = GRAVITY_BOX_INVALID;
        int32_t req_c = 0;
        size_t req_cs = 1U;
        bool has_c = false;
        int32_t req_r = 0;
        size_t req_rs = 1U;
        bool has_r = false;
    };
    std::vector<PendingItemPlacement> pending;
    pending.reserve(children.size());
    int32_t min_c_idx = 0;
    int32_t min_r_idx = 0;
    for (const GravityBoxId ch : children) {
        const BoxRecord& b = tree->boxes[ch];
        const GravityComputedStyleExt* iex = box_ext(tree, ch);
        const bool cs_span = iex != nullptr ? iex->grid_col_end_is_span : (b.style.grid_col_end < 0);
        const bool rs_span = iex != nullptr ? iex->grid_row_end_is_span : (b.style.grid_row_end < 0);
        PendingItemPlacement p;
        p.box = ch;
        resolve_signed_span_and_start(b.style.grid_col_start, b.style.grid_col_end, cs_span,
                                      raw_explicit_col_count, p.req_c, p.req_cs, p.has_c);
        resolve_signed_span_and_start(b.style.grid_row_start, b.style.grid_row_end, rs_span,
                                      raw_explicit_row_count, p.req_r, p.req_rs, p.has_r);
        if (p.has_c) min_c_idx = std::min(min_c_idx, p.req_c);
        if (p.has_r) min_r_idx = std::min(min_r_idx, p.req_r);
        pending.push_back(p);
    }

    const int32_t col_off = -min_c_idx;
    const int32_t row_off = -min_r_idx;
    out_model.explicit_col_offset = col_off;
    out_model.explicit_row_offset = row_off;
    if (col_off > 0) {
        /* CSS Grid §7.6: initial value of grid-auto-columns is `auto` (not `1fr`). */
        const GravityCssLength fallback_col{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        const GridTrackSpec neg_col =
            (auto_col_count > 0U)
                ? GridTrackSpec{auto_cols[0].min_size, auto_cols[0].max_size, auto_cols[0].is_minmax}
                : GridTrackSpec{fallback_col, fallback_col, false};
        out_model.cols.insert(out_model.cols.begin(), static_cast<size_t>(col_off), neg_col);
    }
    if (row_off > 0) {
        const GravityCssLength auto_len{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        const GridTrackSpec neg_row =
            (auto_row_count > 0U)
                ? GridTrackSpec{auto_rows[0].min_size, auto_rows[0].max_size, auto_rows[0].is_minmax}
                : GridTrackSpec{auto_len, auto_len, false};
        out_model.rows.insert(out_model.rows.begin(), static_cast<size_t>(row_off), neg_row);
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

    size_t cursor_r = static_cast<size_t>(row_off);
    size_t cursor_c = static_cast<size_t>(col_off);
    const size_t eff_explicit_cols = std::max(explicit_cols + static_cast<size_t>(col_off), out_model.cols.size());
    const size_t eff_explicit_rows = std::max(explicit_rows + static_cast<size_t>(row_off), out_model.rows.size());
    const size_t col_limit_for_row_flow = col_flow ? 0U : eff_explicit_cols;

    for (const PendingItemPlacement& p : pending) {
        const GravityBoxId ch = p.box;
        const size_t req_c = p.has_c ? static_cast<size_t>(p.req_c + col_off) : 0U;
        const size_t req_r = p.has_r ? static_cast<size_t>(p.req_r + row_off) : 0U;
        const size_t req_cs = p.req_cs;
        const size_t req_rs = p.req_rs;
        const bool has_c = p.has_c;
        const bool has_r = p.has_r;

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
            const size_t row_lim = eff_explicit_rows;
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
    for (GridPlacedItem& gi : out_model.placed) {
        if (out_model.subgrid_cols_active && !out_model.cols.empty()) {
            gi.col = std::min(gi.col, out_model.cols.size() - 1U);
            gi.col_span = std::min(gi.col_span, out_model.cols.size() - gi.col);
        }
        if (out_model.subgrid_rows_active && !out_model.rows.empty()) {
            gi.row = std::min(gi.row, out_model.rows.size() - 1U);
            gi.row_span = std::min(gi.row_span, out_model.rows.size() - gi.row);
        }
        final_cols = std::max(final_cols, gi.col + gi.col_span);
        final_rows = std::max(final_rows, gi.row + gi.row_span);
    }
    if (out_model.subgrid_cols_active && !out_model.cols.empty()) final_cols = out_model.cols.size();
    if (out_model.subgrid_rows_active && !out_model.rows.empty()) final_rows = out_model.rows.size();
    while (out_model.cols.size() < final_cols) {
        if (auto_col_count > 0U) {
            const GravityCssGridTrack& ac = auto_cols[(out_model.cols.size() - tmpl_col_count) % auto_col_count];
            out_model.cols.push_back(GridTrackSpec{ac.min_size, ac.max_size, ac.is_minmax});
        } else {
            /* CSS Grid §7.6: initial value of grid-auto-columns is `auto` (not `1fr`). */
            const GravityCssLength auto_col{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            out_model.cols.push_back(GridTrackSpec{auto_col, auto_col, false});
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
    const GravityComputedStyleExt* gex = box_ext(tree, grid_box);
    if (gex != nullptr && is_vertical_writing_mode(gex->writing_mode)) {
        const size_t num_rows = model.rows.size();
        std::vector<float> row_min(num_rows, 0.0F);
        std::vector<float> row_max(num_rows, 0.0F);
        for (size_t r = 0U; r < num_rows; ++r) {
            const GridTrackSpec& tr = model.rows[r];
            float intr_mn = 0.0F, intr_mx = 0.0F;
            for (const GridPlacedItem& gi : model.placed) {
                if (gi.row == r && gi.row_span == 1U) {
                    const GravityEdgeSizes gim = resolve_edges_px(tree->boxes[gi.box].style.margin, 0.0F);
                    const float mw = gim.left + gim.right;
                    intr_mn = std::max(intr_mn, gi.intr.min_content_width + mw);
                    intr_mx = std::max(intr_mx, gi.intr.max_content_width + mw);
                }
            }
            if (tr.min_len.unit == GRAVITY_LEN_PX) row_min[r] = tr.min_len.value;
            else if (tr.min_len.unit == GRAVITY_LEN_FR) row_min[r] = intr_mn;
            else row_min[r] = eval_track_min_px(tr, 0.0F, intr_mn, intr_mx);
            const GravityCssLength& mxl = tr.is_minmax ? tr.max_len : tr.min_len;
            if (mxl.unit == GRAVITY_LEN_PX) row_max[r] = mxl.value;
            else if (mxl.unit == GRAVITY_LEN_FR || mxl.unit == GRAVITY_LEN_AUTO ||
                     mxl.unit == GRAVITY_LEN_MAX_CONTENT) {
                row_max[r] = std::max(row_min[r], intr_mx);
            } else {
                row_max[r] = std::max(row_min[r], eval_track_max_px(tr, 0.0F, intr_mn, intr_mx));
            }
        }
        const float rgap_sum = model.row_gap * static_cast<float>(num_rows > 0U ? num_rows - 1U : 0U);
        float max_fr_r = 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) max_fr_r = std::max(max_fr_r, row_max[r] / fw);
        }
        res.min_content_width = rgap_sum;
        res.max_content_width = rgap_sum;
        for (size_t r = 0U; r < num_rows; ++r) {
            res.min_content_width += row_min[r];
            const float fw = track_fr(model.rows[r]);
            res.max_content_width += (fw > 0.0F) ? std::max(row_max[r], fw * max_fr_r) : row_max[r];
        }
        const GravityEdgeSizes pad = resolve_edges_px(tree->boxes[grid_box].style.padding, 0.0F);
        const GravityEdgeSizes brd = resolve_edges_px(tree->boxes[grid_box].style.border_width, 0.0F);
        const float chrome = pad.left + pad.right + brd.left + brd.right;
        res.min_content_width += chrome;
        res.max_content_width += chrome;
        return res;
    }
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
    const GravityComputedStyleExt* cont_fex = box_ext(tree, container);
    const GravityCssWritingMode cont_wm =
        (cont_fex != nullptr) ? cont_fex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool cont_is_vert = is_vertical_writing_mode(cont_wm);
    const bool raw_is_row = (cbox.style.flex_direction == GRAVITY_FLEX_ROW ||
                             cbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
    const bool raw_is_rev = (cbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE ||
                             cbox.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
    const bool is_row = (cont_is_vert != raw_is_row);
    const bool base_main_rev = is_physical_axis_reversed(cont_wm, cbox.style.direction, is_row);
    const bool base_cross_rev = is_physical_axis_reversed(cont_wm, cbox.style.direction, !is_row);
    const bool phys_main_rev = (base_main_rev != raw_is_rev);
    const bool wrap_reverse = is_flex_wrap_reverse(cbox.style.flex_wrap);
    const bool phys_cross_rev = (base_cross_rev != wrap_reverse);
    const bool has_explicit_w =
        (cbox.style.width.unit != GRAVITY_LEN_AUTO && cbox.style.width.unit != GRAVITY_LEN_NONE) ||
        cbox.is_stretched_grid_item;
    const bool parent_flex_or_grid =
        (cbox.parent != GRAVITY_BOX_INVALID &&
         (tree->boxes[cbox.parent].kind == GRAVITY_BOX_FLEX ||
          tree->boxes[cbox.parent].kind == GRAVITY_BOX_GRID));
    const bool vert_shrink_cross_w = (!is_row && cont_is_vert && !has_explicit_w && !parent_flex_or_grid);
    const bool has_definite_main = is_row ? true : has_definite_height;
    const GravityEdgeSizes cpad = resolve_edges_px(cbox.style.padding, content_width);
    const GravityEdgeSizes cbrd = resolve_edges_px(cbox.style.border_width, content_width);
    const float cv_chrome = cpad.top + cpad.bottom + cbrd.top + cbrd.bottom;
    auto resolve_cont_h_bound = [&](GravityCssLength len, const char* prop, float fallback_val) -> float {
        if (len.unit == GRAVITY_LEN_NONE || len.unit == GRAVITY_LEN_AUTO) return fallback_val;
        if (!has_definite_height && (len.unit == GRAVITY_LEN_PERCENT || len.unit == GRAVITY_LEN_CALC)) {
            if (len.unit == GRAVITY_LEN_PERCENT || std::fabs(len.percent) > kEps) return fallback_val;
        }
        float v = resolve_box_prop_px(tree, container, prop, len,
                                      has_definite_height ? content_height : 0.0F, fallback_val);
        if (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX && v < kInfinitySize) {
            v = std::max(0.0F, v - cv_chrome);
        }
        return std::max(0.0F, v);
    };
    const float cont_min_h_bound = resolve_cont_h_bound(cbox.style.min_height, "min-height", 0.0F);
    float wrap_max_main = kInfinitySize;
    bool has_wrap_max_main = false;
    {
        const float max_hb = resolve_cont_h_bound(cbox.style.max_height, "max-height", kInfinitySize);
        wrap_max_main = std::max(cont_min_h_bound, max_hb);
        has_wrap_max_main = (!is_row && wrap_max_main < kInfinitySize);
    }
    const float gap_inline_base =
        cont_is_vert ? (has_definite_height ? content_height : 0.0F) : content_width;
    const float gap_block_base =
        cont_is_vert ? (has_explicit_w ? content_width : 0.0F)
                     : (has_definite_height ? content_height : 0.0F);
    const float main_gap =
        resolve_box_prop_px(tree, container, raw_is_row ? "column-gap" : "row-gap",
                            raw_is_row ? cbox.style.column_gap : cbox.style.row_gap,
                            raw_is_row ? gap_inline_base : gap_block_base, 0.0F);
    const float cross_gap =
        resolve_box_prop_px(tree, container, raw_is_row ? "row-gap" : "column-gap",
                            raw_is_row ? cbox.style.row_gap : cbox.style.column_gap,
                            raw_is_row ? gap_block_base : gap_inline_base, 0.0F);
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
        const float editable_line =
            has_contenteditable_attr(tree->document, cbox.dom_node)
                ? (cbox.style.line_height_px > 0.0F ? cbox.style.line_height_px : cbox.style.font_size_px)
                : 0.0F;
        if (vert_shrink_cross_w) {
            const float empty_cw = clamp_dimension_box(tree, container, true, editable_line,
                                                       cbox.style.min_width, cbox.style.max_width,
                                                       content_width, nullptr);
            tree->boxes[container].content_box.width = empty_cw;
            update_border_box_from_content(tree->boxes[container]);
        }
        out_used_height = is_row ? editable_line : 0.0F;
        const float flex_h = has_definite_height ? content_height : out_used_height;
        const GravityRect align_r{cbox.content_box.x, cbox.content_box.y,
                                  tree->boxes[container].content_box.width, flex_h};
        for (const GravityBoxId och : oof_children) {
            if (tree->boxes[och].style.position == GRAVITY_POSITION_ABSOLUTE) {
                tree->boxes[och].oof_align_rect = align_r;
                tree->boxes[och].has_oof_align_rect = true;
            }
        }
        return;
    }

    const bool is_bal_wrap = is_flex_wrap_balance(cbox.style.flex_wrap);
    const size_t flex_lc_req =
        (is_bal_wrap && cont_fex != nullptr && cont_fex->flex_line_count > 1U)
            ? static_cast<size_t>(cont_fex->flex_line_count)
            : 1U;
    size_t active_children_cnt = 0U;
    for (const GravityBoxId ch : children) {
        if (tree->boxes[ch].style.visibility != GRAVITY_VISIBILITY_COLLAPSE) ++active_children_cnt;
    }
    const size_t bal_line_hint = is_bal_wrap ? std::min(active_children_cnt, flex_lc_req) : 1U;
    float bal_cross_avail = -1.0F;
    if (bal_line_hint > 1U) {
        if (!is_row && content_width > 0.0F) {
            bal_cross_avail =
                std::max(0.0F, (content_width - cross_gap * static_cast<float>(bal_line_hint - 1U)) /
                                   static_cast<float>(bal_line_hint));
        } else if (is_row && has_definite_height && content_height > 0.0F) {
            bal_cross_avail =
                std::max(0.0F, (content_height - cross_gap * static_cast<float>(bal_line_hint - 1U)) /
                                   static_cast<float>(bal_line_hint));
        }
    }

    std::vector<FlexItem> items;
    items.reserve(children.size());
    auto run_item_box_layout = [&](GravityBoxId item_id,
                                   const GravityEdgeSizes& item_outer_m,
                                   float cont_w,
                                   float cont_h,
                                   bool has_def_w) {
        BoxRecord& b = tree->boxes[item_id];
        const GravityCssPosition saved_pos = b.style.position;
        if (saved_pos == GRAVITY_POSITION_RELATIVE) {
            b.style.position = GRAVITY_POSITION_STATIC;
        }
        FloatTracker fl_tmp;
        layout_box_node(tree, styles, item_id, cont_w, cont_h, has_def_w, opts, depth + 1U, &fl_tmp,
                        0.0F, nullptr);
        tree->boxes[item_id].style.position = saved_pos;
        tree->boxes[item_id].margin = item_outer_m;
    };
    for (const GravityBoxId ch : children) {
        BoxRecord& b = tree->boxes[ch];
        const GravityComputedStyleExt* ex = box_ext(tree, ch);
        b.padding = resolve_edges_px(b.style.padding, content_width);
        b.border = resolve_edges_px(b.style.border_width, content_width);
        b.margin = resolve_edges_px(b.style.margin, content_width);

        FlexItem it;
        it.box = ch;
        it.outer_margin = b.margin;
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
        it.content_cross_chrome =
            is_row ? (b.padding.top + b.padding.bottom + b.border.top + b.border.bottom)
                   : (b.padding.left + b.padding.right + b.border.left + b.border.right);
        it.outer_cross_chrome =
            it.content_cross_chrome +
            (is_row ? (b.margin.top + b.margin.bottom) : (b.margin.left + b.margin.right));

        const bool has_explicit_basis =
            (b.style.flex_basis.unit != GRAVITY_LEN_AUTO && b.style.flex_basis.unit != GRAVITY_LEN_NONE);
        const GravityCssLength basis_len =
            has_explicit_basis ? b.style.flex_basis : (is_row ? b.style.width : b.style.height);
        const char* basis_prop =
            has_explicit_basis ? "flex-basis" : (is_row ? "width" : "height");

        /* CSS Flexbox §9.2 Case E: flex base size ignores the item's own min/max clamping. */
        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, ch, opts, false, false);
        const bool basis_is_pct_indef =
            !has_definite_main &&
            (basis_len.unit == GRAVITY_LEN_PERCENT || basis_len.unit == GRAVITY_LEN_CALC);
        float measured_col_auto_h = 0.0F;
        if (!basis_is_pct_indef &&
            (basis_len.unit == GRAVITY_LEN_MIN_CONTENT ||
             basis_len.unit == GRAVITY_LEN_MAX_CONTENT ||
             basis_len.unit == GRAVITY_LEN_FIT_CONTENT)) {
            const float min_m = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
            const float max_m = std::max(min_m, intr.max_content_width - it.content_main_chrome);
            if (!is_row) {
                run_item_box_layout(ch, it.outer_margin, content_width, content_height, true);
                it.base_main = tree->boxes[ch].content_box.height;
            } else if (basis_len.unit == GRAVITY_LEN_MIN_CONTENT) {
                it.base_main = min_m;
            } else if (basis_len.unit == GRAVITY_LEN_MAX_CONTENT) {
                it.base_main = max_m;
            } else {
                const float avail_m = std::max(0.0F, avail_main - it.outer_main_chrome);
                it.base_main = std::max(min_m, std::min(max_m, avail_m));
            }
            measured_col_auto_h = it.base_main;
        } else if (!basis_is_pct_indef &&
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
                run_item_box_layout(ch, it.outer_margin, content_width, content_height, false);
                measured_col_auto_h = tree->boxes[ch].content_box.height;
                tree->boxes[ch].style.height = sv_h;
            }
        } else {
            const GravityCssAlign item_cross_align =
                b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
            const bool item_w_auto = (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
            const bool item_stretches_w =
                (!is_row && item_w_auto && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                 item_cross_align == GRAVITY_ALIGN_STRETCH &&
                 !it.margin_cross_start_auto && !it.margin_cross_end_auto);
            const GravityCssLength sv_h_indef = tree->boxes[ch].style.height;
            if (!is_row && !has_definite_main &&
                (sv_h_indef.unit == GRAVITY_LEN_PERCENT ||
                 (sv_h_indef.unit == GRAVITY_LEN_CALC && std::fabs(sv_h_indef.percent) > kEps))) {
                tree->boxes[ch].style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            }
            const bool use_bal_w =
                (!is_row && bal_cross_avail >= 0.0F && item_w_auto);
            const bool use_bal_h =
                (is_row && bal_cross_avail >= 0.0F && ex != nullptr &&
                 is_vertical_writing_mode(ex->writing_mode) &&
                 (sv_h_indef.unit == GRAVITY_LEN_AUTO || sv_h_indef.unit == GRAVITY_LEN_NONE));
            const float eff_pass1_w = use_bal_w ? bal_cross_avail : content_width;
            const float eff_pass1_h =
                use_bal_h ? bal_cross_avail : (has_definite_height ? content_height : 0.0F);
            run_item_box_layout(ch, it.outer_margin, eff_pass1_w, eff_pass1_h,
                                use_bal_w ? false : item_stretches_w);
            tree->boxes[ch].style.height = sv_h_indef;
            measured_col_auto_h = tree->boxes[ch].content_box.height;
            const bool vert_row_measured =
                (is_row && ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
                 !b.has_intrinsic_hint &&
                 (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE));
            it.base_main = is_row ? (vert_row_measured ? tree->boxes[ch].content_box.width
                                                       : std::max(0.0F, intr.max_content_width - it.content_main_chrome))
                                  : measured_col_auto_h;
        }

        const GravityComputedStyleExt* iex_min = box_ext(tree, ch);
        const float item_ratio =
            (iex_min != nullptr && iex_min->has_aspect_ratio && iex_min->aspect_ratio > 0.0F)
                ? iex_min->aspect_ratio
                : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                       ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                       : 0.0F);
        const GravityCssAlign item_ca = b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
        const bool is_content_basis =
            (!has_explicit_basis &&
             (is_row ? (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE)
                     : (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE ||
                        basis_is_pct_indef))) ||
            (b.style.flex_basis.unit == GRAVITY_LEN_AUTO);
        if (is_content_basis && item_ratio > 0.0F) {
            const GravityCssLength csz_l = is_row ? b.style.height : b.style.width;
            const GravityCssLength cmin_l = is_row ? b.style.min_height : b.style.min_width;
            const GravityCssLength cmax_l = is_row ? b.style.max_height : b.style.max_width;
            const float cbasis = is_row ? (has_definite_height ? content_height : 0.0F) : content_width;
            const bool stretch_cross =
                (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP && item_ca == GRAVITY_ALIGN_STRETCH &&
                 !it.margin_cross_start_auto && !it.margin_cross_end_auto &&
                 (csz_l.unit == GRAVITY_LEN_AUTO || csz_l.unit == GRAVITY_LEN_NONE) &&
                 (is_row ? has_definite_height : true));
            const bool expl_def_cross =
                (csz_l.unit == GRAVITY_LEN_PX ||
                 ((csz_l.unit == GRAVITY_LEN_PERCENT || csz_l.unit == GRAVITY_LEN_CALC) && cbasis > 0.0F));
            if (stretch_cross || expl_def_cross) {
                float raw_cross_c =
                    stretch_cross
                        ? std::max(0.0F, cbasis - it.outer_cross_chrome)
                        : resolve_box_prop_px(tree, ch, is_row ? "height" : "width", csz_l, cbasis, 0.0F);
                if (!stretch_cross && b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    raw_cross_c = std::max(0.0F, raw_cross_c - it.content_cross_chrome);
                }
                float cmn = 0.0F;
                if (cmin_l.unit == GRAVITY_LEN_PX ||
                    ((cmin_l.unit == GRAVITY_LEN_PERCENT || cmin_l.unit == GRAVITY_LEN_CALC) && cbasis > 0.0F)) {
                    cmn = resolve_box_prop_px(tree, ch, is_row ? "min-height" : "min-width", cmin_l, cbasis, 0.0F);
                    if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                        cmn = std::max(0.0F, cmn - it.content_cross_chrome);
                    }
                }
                float cmx = kInfinitySize;
                if (cmax_l.unit == GRAVITY_LEN_PX ||
                    ((cmax_l.unit == GRAVITY_LEN_PERCENT || cmax_l.unit == GRAVITY_LEN_CALC) && cbasis > 0.0F)) {
                    cmx = resolve_box_prop_px(tree, ch, is_row ? "max-height" : "max-width", cmax_l, cbasis,
                                              kInfinitySize);
                    if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                        cmx = std::max(0.0F, cmx - it.content_cross_chrome);
                    }
                }
                const float eff_def_c = std::clamp(raw_cross_c, cmn, std::max(cmn, cmx));
                float ratio_main = is_row ? (eff_def_c * item_ratio) : (eff_def_c / item_ratio);
                if (!b.has_intrinsic_hint && is_row) {
                    const float min_c = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
                    ratio_main = std::max(ratio_main, min_c);
                }
                it.base_main = ratio_main;
            }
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
        const auto ov_nonscroll = [](GravityCssOverflow ov) noexcept -> bool {
            return ov == GRAVITY_OVERFLOW_VISIBLE || ov == GRAVITY_OVERFLOW_CLIP;
        };
        const bool is_nonscroll =
            ov_nonscroll(b.style.overflow_x) && ov_nonscroll(b.style.overflow_y) &&
            (ex == nullptr || (ov_nonscroll(ex->overflow_x) && ov_nonscroll(ex->overflow_y)));

        if (has_explicit_min && min_l.unit != GRAVITY_LEN_AUTO && min_l.unit != GRAVITY_LEN_NONE) {
            float mm = 0.0F;
            if (min_l.unit == GRAVITY_LEN_MIN_CONTENT || min_l.unit == GRAVITY_LEN_MAX_CONTENT ||
                min_l.unit == GRAVITY_LEN_FIT_CONTENT) {
                if (!is_row) {
                    mm = std::max(0.0F, measured_col_auto_h);
                } else {
                    const float min_c = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
                    const float max_c = std::max(min_c, intr.max_content_width - it.content_main_chrome);
                    if (min_l.unit == GRAVITY_LEN_MIN_CONTENT) mm = min_c;
                    else if (min_l.unit == GRAVITY_LEN_MAX_CONTENT) mm = max_c;
                    else mm = std::max(min_c, std::min(max_c, std::max(0.0F, avail_main - it.outer_main_chrome)));
                }
            } else {
                mm = resolve_box_prop_px(tree, ch, is_row ? "min-width" : "min-height", min_l,
                                         avail_main, 0.0F);
                if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    mm = std::max(0.0F, mm - it.content_main_chrome);
                }
            }
            it.min_main = mm;
        } else if (!has_explicit_min && is_nonscroll) {
            const IntrinsicSizes content_intr =
                (is_row && b.style.width.unit == GRAVITY_LEN_PX)
                    ? compute_intrinsic_sizes(tree, ch, opts, true)
                    : intr;
            float content_sugg =
                is_row ? std::max(0.0F, content_intr.min_content_width - it.content_main_chrome)
                       : std::max(0.0F, measured_col_auto_h);
            if (item_ratio > 0.0F) {
                const GravityCssLength cross_min_l = is_row ? b.style.min_height : b.style.min_width;
                const GravityCssLength cross_max_l = is_row ? b.style.max_height : b.style.max_width;
                const GravityCssLength cross_sz_l = is_row ? b.style.height : b.style.width;
                const float cross_basis = is_row ? (has_definite_height ? content_height : 0.0F) : content_width;
                const float cross_intr_h = b.has_intrinsic_hint ? b.intrinsic_hint_h : content_sugg / item_ratio;
                const float cross_intr_w = b.has_intrinsic_hint ? b.intrinsic_hint_w : content_sugg;
                const bool stretch_cross_min =
                    (is_row && has_definite_height && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                     item_ca == GRAVITY_ALIGN_STRETCH &&
                     (cross_sz_l.unit == GRAVITY_LEN_AUTO || cross_sz_l.unit == GRAVITY_LEN_NONE) &&
                     !it.margin_cross_start_auto && !it.margin_cross_end_auto);
                const float raw_cross =
                    stretch_cross_min
                        ? std::max(0.0F, cross_basis - it.outer_cross_chrome)
                        : ((cross_sz_l.unit == GRAVITY_LEN_PX ||
                            ((cross_sz_l.unit == GRAVITY_LEN_PERCENT || cross_sz_l.unit == GRAVITY_LEN_CALC) &&
                             cross_basis > 0.0F))
                               ? resolve_box_prop_px(tree, ch, is_row ? "height" : "width", cross_sz_l,
                                                     cross_basis, 0.0F)
                               : (is_row ? cross_intr_h : cross_intr_w));
                float cmin = 0.0F;
                if (cross_min_l.unit == GRAVITY_LEN_PX ||
                    ((cross_min_l.unit == GRAVITY_LEN_PERCENT || cross_min_l.unit == GRAVITY_LEN_CALC) &&
                     cross_basis > 0.0F)) {
                    cmin = resolve_box_prop_px(tree, ch, is_row ? "min-height" : "min-width",
                                               cross_min_l, cross_basis, 0.0F);
                }
                float cmax = kInfinitySize;
                if (cross_max_l.unit == GRAVITY_LEN_PX ||
                    ((cross_max_l.unit == GRAVITY_LEN_PERCENT || cross_max_l.unit == GRAVITY_LEN_CALC) &&
                     cross_basis > 0.0F)) {
                    cmax = resolve_box_prop_px(tree, ch, is_row ? "max-height" : "max-width",
                                               cross_max_l, cross_basis, kInfinitySize);
                }
                const float eff_cross = std::clamp(raw_cross, cmin, std::max(cmin, cmax));
                const float transferred = is_row ? (eff_cross * item_ratio) : (eff_cross / item_ratio);
                const bool has_cross_constraint =
                    stretch_cross_min ||
                    (cmin > 0.0F || cmax < kInfinitySize || cross_sz_l.unit == GRAVITY_LEN_PX ||
                     ((cross_sz_l.unit == GRAVITY_LEN_PERCENT || cross_sz_l.unit == GRAVITY_LEN_CALC) &&
                      cross_basis > 0.0F));
                if (has_cross_constraint) {
                    content_sugg = b.has_intrinsic_hint ? transferred : std::max(content_sugg, transferred);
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
        if (b.kind == GRAVITY_BOX_TABLE) {
            const float tbl_min_c = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
            it.min_main = std::max(it.min_main, tbl_min_c);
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
        if (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP ||
            (!has_wrap_limit && (!is_bal_wrap || bal_line_hint <= 1U))) {
            lines.push_back(FlexLine{0U, items.size(), 0.0F});
        } else {
            auto pack_flex_budget = [&](float line_budget, std::vector<FlexLine>& out_ln) {
                out_ln.clear();
                size_t start = 0U;
                float used = 0.0F;
                bool line_has_active = false;
                for (size_t i = 0U; i < items.size(); ++i) {
                    const float eff_max_i = std::max(items[i].min_main, items[i].max_main);
                    const float hypo_i = std::clamp(items[i].base_main, items[i].min_main, eff_max_i);
                    const float item_main =
                        items[i].is_collapsed ? 0.0F : (hypo_i + items[i].outer_main_chrome);
                    const float gap_add = (!items[i].is_collapsed && line_has_active) ? main_gap : 0.0F;
                    if (i > start && line_has_active && !items[i].is_collapsed &&
                        used + gap_add + item_main > line_budget + kEps) {
                        out_ln.push_back(FlexLine{start, i - start, 0.0F});
                        start = i;
                        used = item_main;
                        line_has_active = true;
                    } else {
                        used += gap_add + item_main;
                        if (!items[i].is_collapsed) line_has_active = true;
                    }
                }
                if (start < items.size()) {
                    out_ln.push_back(FlexLine{start, items.size() - start, 0.0F});
                }
            };
            const float eff_pack_lim = has_wrap_limit ? wrap_limit_main : kInfinitySize;
            pack_flex_budget(eff_pack_lim, lines);
            if (is_bal_wrap) {
                std::vector<size_t> active_indices;
                active_indices.reserve(items.size());
                for (size_t idx = 0U; idx < items.size(); ++idx) {
                    if (!items[idx].is_collapsed) active_indices.push_back(idx);
                }
                const size_t active_m = active_indices.size();
                const size_t target_lines = std::min(active_m, std::max(lines.size(), flex_lc_req));
                if (target_lines > 1U && active_m >= target_lines) {
                    if (active_m <= static_cast<size_t>(GRAVITY_CSS_FLEX_BALANCE_DP_MAX_ITEMS)) {
                        std::vector<double> pref_w(active_m + 1U, 0.0);
                        for (size_t i = 0U; i < active_m; ++i) {
                            const FlexItem& fi = items[active_indices[i]];
                            const float eff_max_i = std::max(fi.min_main, fi.max_main);
                            const float hypo_i = std::clamp(fi.base_main, fi.min_main, eff_max_i);
                            pref_w[i + 1U] = pref_w[i] + static_cast<double>(hypo_i + fi.outer_main_chrome);
                        }
                        auto span_len = [&](size_t s, size_t e) noexcept -> double {
                            const size_t cnt = e - s;
                            return (pref_w[e] - pref_w[s]) +
                                   static_cast<double>(main_gap) * static_cast<double>(cnt > 1U ? cnt - 1U : 0U);
                        };
                        const size_t stride = active_m + 1U;
                        const double inf_cost = std::numeric_limits<double>::infinity();
                        static constexpr double kBalanceTieEps = 1.0e-3;
                        std::vector<double> dp((target_lines + 1U) * stride, inf_cost);
                        std::vector<size_t> next_brk((target_lines + 1U) * stride, active_m);
                        for (size_t i = 0U; i < active_m; ++i) {
                            const double lw = span_len(i, active_m);
                            const bool valid = (active_m - i == 1U) || !has_wrap_limit ||
                                               (lw <= static_cast<double>(wrap_limit_main) + static_cast<double>(kEps));
                            if (valid) {
                                dp[1U * stride + i] = lw * lw;
                                next_brk[1U * stride + i] = active_m;
                            }
                        }
                        for (size_t k = 2U; k <= target_lines; ++k) {
                            const size_t max_i = active_m - k;
                            for (size_t i = 0U; i <= max_i; ++i) {
                                const size_t max_j = active_m - (k - 1U);
                                double best_c = inf_cost;
                                size_t best_j = i + 1U;
                                /* Descending j preserves ties with maximal items on earlier lines (start-bias). */
                                for (size_t j = max_j; j >= i + 1U; --j) {
                                    const double lw = span_len(i, j);
                                    const bool single = (j - i == 1U);
                                    if (has_wrap_limit && !single &&
                                        lw > static_cast<double>(wrap_limit_main) + static_cast<double>(kEps)) {
                                        continue;
                                    }
                                    const double rem = dp[(k - 1U) * stride + j];
                                    if (!std::isfinite(rem)) continue;
                                    const double cand = lw * lw + rem;
                                    if (cand < best_c - kBalanceTieEps) {
                                        best_c = cand;
                                        best_j = j;
                                    }
                                }
                                dp[k * stride + i] = best_c;
                                next_brk[k * stride + i] = best_j;
                            }
                        }
                        if (std::isfinite(dp[target_lines * stride + 0U])) {
                            lines.clear();
                            size_t cur_a = 0U;
                            for (size_t k = target_lines; k >= 1U; --k) {
                                const size_t nxt_a = next_brk[k * stride + cur_a];
                                const size_t raw_s = (k == target_lines) ? 0U : active_indices[cur_a];
                                const size_t raw_e = (k == 1U) ? items.size() : active_indices[nxt_a];
                                lines.push_back(FlexLine{raw_s, raw_e - raw_s, 0.0F});
                                cur_a = nxt_a;
                            }
                        }
                    } else if (has_wrap_limit) {
                        float lo = 0.0F;
                        for (const FlexItem& fi : items) {
                            if (!fi.is_collapsed) {
                                const float eff_max_i = std::max(fi.min_main, fi.max_main);
                                const float hypo_i = std::clamp(fi.base_main, fi.min_main, eff_max_i);
                                lo = std::max(lo, hypo_i + fi.outer_main_chrome);
                            }
                        }
                        float hi = wrap_limit_main;
                        if (lo > 0.0F && lo < hi) {
                            float best_b = hi;
                            std::vector<FlexLine> probe;
                            constexpr size_t kFlexBalIters = 16U;
                            for (size_t it = 0U; it < kFlexBalIters; ++it) {
                                const float mid = lo + (hi - lo) * kHalf;
                                pack_flex_budget(mid, probe);
                                if (probe.size() <= target_lines) {
                                    best_b = mid;
                                    hi = mid;
                                } else {
                                    lo = mid;
                                }
                            }
                            if (best_b < wrap_limit_main) pack_flex_budget(best_b, lines);
                        }
                    }
                }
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
                const bool is_def_col_h = (!is_row && (has_definite_main || saved_h.unit == GRAVITY_LEN_PX));
                const bool is_indef_max_col_h =
                    (!is_row && !is_def_col_h && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                     has_wrap_max_main);
                if (is_row) {
                    b.style.width = GravityCssLength{
                        GRAVITY_LEN_PX, is_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                } else if (is_def_col_h) {
                    b.style.height = GravityCssLength{
                        GRAVITY_LEN_PX, is_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                } else if (saved_h.unit == GRAVITY_LEN_PERCENT ||
                           (saved_h.unit == GRAVITY_LEN_CALC && std::fabs(saved_h.percent) > kEps)) {
                    b.style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                }
                const GravityCssAlign pass2_align =
                    b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
                const bool pass2_w_auto =
                    (saved_w.unit == GRAVITY_LEN_AUTO || saved_w.unit == GRAVITY_LEN_NONE);
                const bool pass2_stretch_w =
                    (!is_row && !vert_shrink_cross_w && pass2_w_auto &&
                     cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                     pass2_align == GRAVITY_ALIGN_STRETCH &&
                     !it.margin_cross_start_auto && !it.margin_cross_end_auto);
                const GravityComputedStyleExt* p2_ex = box_ext(tree, it.box);
                const bool p2_bal_w =
                    (!is_row && bal_cross_avail >= 0.0F && pass2_w_auto);
                const bool p2_bal_h =
                    (is_row && bal_cross_avail >= 0.0F && p2_ex != nullptr &&
                     is_vertical_writing_mode(p2_ex->writing_mode) &&
                     (saved_h.unit == GRAVITY_LEN_AUTO || saved_h.unit == GRAVITY_LEN_NONE));
                const float p2_cont_w = p2_bal_w ? bal_cross_avail : content_width;
                const float p2_cont_h =
                    is_row ? (p2_bal_h ? bal_cross_avail : (has_definite_height ? content_height : 0.0F))
                           : (is_def_col_h ? it.target_main : 0.0F);
                run_item_box_layout(it.box, it.outer_margin, p2_cont_w, p2_cont_h,
                                    is_row ? true : (p2_bal_w ? false : pass2_stretch_w));
                tree->boxes[it.box].style.width = saved_w;
                tree->boxes[it.box].style.height = saved_h;

                if (is_indef_max_col_h) {
                    tree->boxes[it.box].content_box.height = it.target_main;
                    update_border_box_from_content(tree->boxes[it.box]);
                } else if (!is_row && !is_def_col_h) {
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
                    const float dist_start = phys_cross_rev ? (it.cross_size - b_off) : b_off;
                    const float dist_end = it.cross_size - dist_start;
                    max_over = std::max(max_over, dist_start);
                    max_under = std::max(max_under, dist_end);
                    any_base = true;
                }
                if (any_base) {
                    ln.cross_size = std::max(ln.cross_size, max_over + max_under);
                }
            }
            total_cross += ln.cross_size;
            if (li > 0U) total_cross += cross_gap;
        }

        if (is_row) {
            if (has_definite_height) {
                container_cross = content_height;
            } else {
                container_cross = std::max(cont_min_h_bound, std::min(total_cross, wrap_max_main));
            }
        } else if (vert_shrink_cross_w) {
            container_cross = clamp_dimension_box(tree, container, true, total_cross,
                                                  cbox.style.min_width, cbox.style.max_width,
                                                  content_width, nullptr);
            tree->boxes[container].content_box.width = container_cross;
        } else {
            container_cross = content_width;
        }
        /* CSS Flexbox §9.8: if single-line row container height became definite via min/max-height,
         * re-resolve children whose height/min-height/max-height depend on percentage of container_cross. */
        if (is_row && !has_definite_height && lines.size() == 1U &&
            std::fabs(container_cross - total_cross) > kEps && container_cross > 0.0F) {
            auto has_pct_len = [](GravityCssLength l) noexcept -> bool {
                return l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC;
            };
            for (size_t i = 0U; i < lines[0].count; ++i) {
                FlexItem& it = items[lines[0].start_idx + i];
                if (it.is_collapsed) continue;
                BoxRecord& rb = tree->boxes[it.box];
                if (!has_pct_len(rb.style.height) && !has_pct_len(rb.style.min_height) &&
                    !has_pct_len(rb.style.max_height)) {
                    continue;
                }
                const GravityCssLength sv_w = rb.style.width;
                const bool r_bb = (rb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                rb.style.width = GravityCssLength{
                    GRAVITY_LEN_PX, r_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                run_item_box_layout(it.box, it.outer_margin, content_width, container_cross, true);
                tree->boxes[it.box].style.width = sv_w;
                it.cross_size = tree->boxes[it.box].border_box.height + it.outer_margin.top + it.outer_margin.bottom;
            }
        }
        cross_start_off = 0.0F;
        cross_step_gap = cross_gap;
        const bool definite_cross = is_row ? (has_definite_height || container_cross != total_cross)
                                           : !vert_shrink_cross_w;
        if (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP && lines.size() == 1U) {
            if (definite_cross || container_cross > lines[0].cross_size) {
                lines[0].cross_size = container_cross;
                total_cross = container_cross;
            }
        } else if (lines.size() > 0U && std::fabs(container_cross - total_cross) > 0.0F &&
                   (definite_cross || container_cross > total_cross)) {
            if (cbox.style.align_content == GRAVITY_ALIGN_STRETCH && container_cross > total_cross) {
                const float add_each = (container_cross - total_cross) / static_cast<float>(lines.size());
                for (FlexLine& ln : lines) ln.cross_size += add_each;
                total_cross = container_cross;
            } else {
                const GravityComputedStyleExt* cex_ac = box_ext(tree, container);
                const uint8_t ac_flags = cex_ac != nullptr ? cex_ac->align_content_flags : 0U;
                const bool ac_safe = ((ac_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
                const bool ac_logical_se = ((ac_flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U);
                const float free_cross_lines = container_cross - total_cross;
                const GravityCssAlign eff_ac =
                    ac_logical_se ? mirror_align_for_reverse(cbox.style.align_content, wrap_reverse)
                                  : cbox.style.align_content;
                if (ac_safe && free_cross_lines < 0.0F) {
                    cross_start_off = wrap_reverse ? free_cross_lines : 0.0F;
                    cross_step_gap = cross_gap;
                } else {
                    compute_just_offsets(eff_ac, ac_safe, free_cross_lines, lines.size(),
                                         cross_gap, cross_start_off, cross_step_gap);
                }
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

    for (const FlexItem& it : items) {
        tree->boxes[it.box].is_visual_first_flex_line = false;
        tree->boxes[it.box].is_visual_last_flex_line = false;
    }
    if (!lines.empty()) {
        const FlexLine& vf = phys_cross_rev ? lines.back() : lines.front();
        const FlexLine& vl = phys_cross_rev ? lines.front() : lines.back();
        for (size_t i = 0U; i < vf.count; ++i) {
            tree->boxes[items[vf.start_idx + i].box].is_visual_first_flex_line = true;
        }
        for (size_t i = 0U; i < vl.count; ++i) {
            tree->boxes[items[vl.start_idx + i].box].is_visual_last_flex_line = true;
        }
    }
    float max_line_main_used = 0.0F;
    for (const FlexLine& ln : lines) {
        size_t active_cnt = 0U;
        float used_m = 0.0F;
        for (size_t i = 0U; i < ln.count; ++i) {
            const FlexItem& it = items[ln.start_idx + i];
            if (it.is_collapsed) continue;
            used_m += it.target_main + it.outer_main_chrome;
            ++active_cnt;
        }
        if (active_cnt > 1U) used_m += main_gap * static_cast<float>(active_cnt - 1U);
        max_line_main_used = std::max(max_line_main_used, used_m);
    }
    const float final_avail_main =
        has_definite_main ? avail_main
                          : std::max(cont_min_h_bound, std::min(max_line_main_used, wrap_max_main));

    const float effective_box_w = vert_shrink_cross_w ? container_cross : content_width;
    const float cross_span = is_row ? container_cross : effective_box_w;
    const float cross_base = is_row ? cbox.content_box.y : cbox.content_box.x;
    float cur_cross = cross_start_off;
    for (size_t li = 0U; li < lines.size(); ++li) {
        const FlexLine& ln = lines[li];
        const float line_cross_origin =
            phys_cross_rev ? (cross_base + cross_span - cur_cross - ln.cross_size)
                           : (cross_base + cur_cross);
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

        const float free_main = final_avail_main - used_main;
        const float auto_m_share =
            (auto_main_margins > 0U && free_main > 0.0F)
                ? (free_main / static_cast<float>(auto_main_margins))
                : 0.0F;

        float main_off = 0.0F;
        float step_gap = main_gap;
        const GravityComputedStyleExt* cont_ext = box_ext(tree, container);
        const uint8_t just_flags = cont_ext != nullptr ? cont_ext->justify_content_flags : 0U;
        const bool just_safe = ((just_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
        const bool just_phys_lr = ((just_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U);
        const bool just_logical_se = ((just_flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U);
        if (auto_main_margins == 0U) {
            GravityCssAlign eff_just = cbox.style.justify_content;
            if (just_phys_lr) {
                /* CSS Box Alignment 3 §5.1.1: left/right parallel horizontal use physical side; else start. */
                if (!is_row) eff_just = mirror_align_for_reverse(GRAVITY_ALIGN_FLEX_START, base_main_rev);
            } else if (just_logical_se) {
                eff_just = mirror_align_for_reverse(eff_just, base_main_rev);
            } else {
                eff_just = mirror_align_for_reverse(eff_just, phys_main_rev);
            }
            if (just_safe && free_main < 0.0F) {
                main_off = base_main_rev ? free_main : 0.0F;
                step_gap = main_gap;
            } else {
                compute_just_offsets(eff_just, just_safe, free_main, active_cnt, main_gap, main_off, step_gap);
            }
        }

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
            const float dist_start = phys_cross_rev ? (item_cross - b_from_min) : b_from_min;
            line_max_base_dist = std::max(line_max_base_dist, dist_start);
        }

        float cur_main = (is_row ? cbox.content_box.x : cbox.content_box.y) + main_off;
        size_t active_seen = 0U;
        for (size_t k = 0U; k < ln.count; ++k) {
            const size_t idx = phys_main_rev ? (ln.start_idx + ln.count - 1U - k) : (ln.start_idx + k);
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

            const GravityComputedStyleExt* iex = box_ext(tree, it.box);
            const GravityCssAlign raw_cross_align =
                b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
            const uint8_t cross_flags =
                b.style.has_align_self ? (iex != nullptr ? iex->align_self_flags : 0U)
                                       : (cont_ext != nullptr ? cont_ext->align_items_flags : 0U);
            const bool cross_logical_se = ((cross_flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U);
            const bool cross_self_dir = ((cross_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U);
            const bool cross_safe = ((cross_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
            const GravityCssAlign unmirrored_align =
                (raw_cross_align == GRAVITY_ALIGN_STRETCH) ? GRAVITY_ALIGN_FLEX_START : raw_cross_align;
            const GravityCssWritingMode item_wm =
                (iex != nullptr) ? iex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            const bool eff_cross_rev =
                cross_self_dir ? is_physical_axis_reversed(item_wm, b.style.direction, !is_row)
                               : (cross_logical_se ? base_cross_rev : phys_cross_rev);
            const GravityCssAlign align =
                (raw_cross_align == GRAVITY_ALIGN_STRETCH &&
                 !it.margin_cross_start_auto && !it.margin_cross_end_auto &&
                 ((is_row && b.style.height.unit == GRAVITY_LEN_AUTO) ||
                  (!is_row && b.style.width.unit == GRAVITY_LEN_AUTO)))
                    ? GRAVITY_ALIGN_STRETCH
                    : mirror_align_for_reverse(unmirrored_align, eff_cross_rev);

            if (align == GRAVITY_ALIGN_STRETCH) {
                const float stretched = std::max(0.0F, ln.cross_size - it.outer_cross_chrome);
                const float prev_c = is_row ? b.content_box.height : b.content_box.width;
                const bool need_relayout =
                    (std::fabs(stretched - prev_c) > kEps) ||
                    (is_row && !has_definite_height && has_pct_height_subtree(tree, it.box));
                if (need_relayout &&
                    (b.first_child != GRAVITY_BOX_INVALID || b.kind == GRAVITY_BOX_FLEX ||
                     b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_TABLE || b.has_intrinsic_hint)) {
                    const GravityCssLength sv_w = b.style.width;
                    const GravityCssLength sv_h = b.style.height;
                    const bool s_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                    const bool stretch_def_col_h =
                        (has_definite_main || sv_h.unit == GRAVITY_LEN_PX);
                    if (is_row) {
                        b.style.width = GravityCssLength{
                            GRAVITY_LEN_PX, s_bb ? (it.target_main + it.content_main_chrome) : it.target_main,
                            0.0F};
                        b.style.height = GravityCssLength{
                            GRAVITY_LEN_PX, s_bb ? (stretched + it.content_cross_chrome) : stretched, 0.0F};
                        run_item_box_layout(it.box, it.outer_margin, content_width, stretched, true);
                    } else {
                        b.style.width = GravityCssLength{
                            GRAVITY_LEN_PX, s_bb ? (stretched + it.content_cross_chrome) : stretched, 0.0F};
                        if (stretch_def_col_h) {
                            b.style.height = GravityCssLength{
                                GRAVITY_LEN_PX, s_bb ? (it.target_main + it.content_main_chrome) : it.target_main,
                                0.0F};
                        } else if (sv_h.unit == GRAVITY_LEN_PERCENT ||
                                   (sv_h.unit == GRAVITY_LEN_CALC && std::fabs(sv_h.percent) > kEps)) {
                            b.style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                        }
                        run_item_box_layout(it.box, it.outer_margin, content_width,
                                            stretch_def_col_h ? it.target_main : 0.0F, true);
                        if (!stretch_def_col_h && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                            has_wrap_max_main) {
                            tree->boxes[it.box].content_box.height = it.target_main;
                        }
                    }
                    tree->boxes[it.box].style.width = sv_w;
                    tree->boxes[it.box].style.height = sv_h;
                }
                if (is_row) tree->boxes[it.box].content_box.height = stretched;
                else tree->boxes[it.box].content_box.width = stretched;
                update_border_box_from_content(tree->boxes[it.box]);
            }

            if (it.margin_main_start_auto) {
                if (is_row) b.margin.left = auto_m_share;
                else b.margin.top = auto_m_share;
            }
            if (it.margin_main_end_auto) {
                if (is_row) b.margin.right = auto_m_share;
                else b.margin.bottom = auto_m_share;
            }

            const float item_cross = is_row ? (b.border_box.height + b.margin.top + b.margin.bottom)
                                            : (b.border_box.width + b.margin.left + b.margin.right);
            float cross_off = 0.0F;
            const float free_cross = ln.cross_size - item_cross;
            const float pos_free_cross = std::max(0.0F, free_cross);
            if (it.margin_cross_start_auto && it.margin_cross_end_auto) {
                cross_off = pos_free_cross * kHalf;
            } else if (it.margin_cross_start_auto) {
                cross_off = pos_free_cross;
            } else if (!it.margin_cross_end_auto) {
                if (free_cross < 0.0F && cross_safe) {
                    cross_off = base_cross_rev ? free_cross : 0.0F;
                } else if (align == GRAVITY_ALIGN_FLEX_END) {
                    cross_off = free_cross;
                } else if (align == GRAVITY_ALIGN_CENTER) {
                    cross_off = free_cross * kHalf;
                } else if (align == GRAVITY_ALIGN_BASELINE) {
                    const float b_from_min = item_cross_baseline_from_min(it.box, b, item_cross);
                    cross_off = phys_cross_rev ? (ln.cross_size - line_max_base_dist - b_from_min)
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
        out_used_height = container_cross;
    } else {
        out_used_height = max_line_main_used;
    }
    const float final_h_for_rel = has_definite_height ? content_height : out_used_height;
    const bool cont_rtl_rel = (cbox.style.direction == GRAVITY_DIRECTION_RTL);
    for (const FlexItem& it : items) {
        if (it.is_collapsed) continue;
        if (tree->boxes[it.box].style.position == GRAVITY_POSITION_RELATIVE) {
            float rx = 0.0F;
            float ry = 0.0F;
            compute_relative_inset_offset(tree, it.box, content_width, final_h_for_rel, cont_rtl_rel, rx, ry);
            shift_box_subtree(tree, it.box, rx, ry);
        }
    }
    {
        const float flex_h = has_definite_height ? content_height : out_used_height;
        const GravityRect align_r{cbox.content_box.x, cbox.content_box.y, effective_box_w, flex_h};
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
    if (model.placed.empty() && model.oof_children.empty() && num_rows == 0U) {
        out_used_height = 0.0F;
        return;
    }

    if (cex != nullptr && (cex->grid_rows_masonry || cex->grid_cols_masonry)) {
        /* CSS Grid Level 3: Waterfall Masonry Track Placement */
        if (cex->grid_rows_masonry && num_cols > 0U) {
            std::vector<float> cw_vec(num_cols, 0.0F);
            float fixed_w = model.col_gap * static_cast<float>(num_cols > 1U ? num_cols - 1U : 0U);
            float tot_fr = 0.0F;
            for (size_t c = 0U; c < num_cols; ++c) {
                const GridTrackSpec& tr = model.cols[c];
                const float fw = track_fr(tr);
                if (fw > 0.0F) {
                    tot_fr += fw;
                } else {
                    float wpx = eval_track_min_px(tr, content_width, 0.0F, 0.0F);
                    if (wpx <= 0.0F) {
                        for (const GridPlacedItem& gi : model.placed) {
                            if (gi.col == c && gi.col_span == 1U) {
                                wpx = std::max(wpx, gi.intr.max_content_width);
                            }
                        }
                    }
                    cw_vec[c] = wpx;
                    fixed_w += wpx;
                }
            }
            const float fr_px = tot_fr > kEps ? (std::max(0.0F, content_width - fixed_w) / tot_fr) : 0.0F;
            for (size_t c = 0U; c < num_cols; ++c) {
                const float fw = track_fr(model.cols[c]);
                if (fw > 0.0F) cw_vec[c] = fw * fr_px;
            }
            std::vector<float> cx_vec(num_cols, cbox.content_box.x);
            for (size_t c = 1U; c < num_cols; ++c) {
                cx_vec[c] = cx_vec[c - 1U] + cw_vec[c - 1U] + model.col_gap;
            }
            std::vector<float> col_cursor_y(num_cols, cbox.content_box.y);
            for (const GridPlacedItem& gi : model.placed) {
                const size_t sp = std::min(gi.col_span, num_cols);
                size_t best_c = std::min(gi.col, num_cols - sp);
                if (tree->boxes[gi.box].style.grid_col_start == 0 &&
                    tree->boxes[gi.box].style.grid_col_end == 0) {
                    float best_y = kInfinitySize;
                    for (size_t c = 0U; c + sp <= num_cols; ++c) {
                        float mx = 0.0F;
                        for (size_t k = 0U; k < sp; ++k) mx = std::max(mx, col_cursor_y[c + k]);
                        if (mx < best_y - kEps) {
                            best_y = mx;
                            best_c = c;
                        }
                    }
                }
                float span_w = model.col_gap * static_cast<float>(sp > 1U ? sp - 1U : 0U);
                for (size_t k = 0U; k < sp; ++k) span_w += cw_vec[best_c + k];
                float start_y = cbox.content_box.y;
                for (size_t k = 0U; k < sp; ++k) start_y = std::max(start_y, col_cursor_y[best_c + k]);

                FloatTracker fl_m;
                tree->boxes[gi.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
                layout_box_node(tree, styles, gi.box, span_w, 0.0F, true, opts, depth + 1U,
                                &fl_m, 0.0F, nullptr);
                const BoxRecord& done = tree->boxes[gi.box];
                const float dst_x = cx_vec[best_c] + done.margin.left;
                const float dst_y = start_y + done.margin.top;
                shift_box_subtree(tree, gi.box, dst_x - done.border_box.x, dst_y - done.border_box.y);
                const float next_y =
                    start_y + done.border_box.height + done.margin.top + done.margin.bottom + model.row_gap;
                for (size_t k = 0U; k < sp; ++k) col_cursor_y[best_c + k] = next_y;
            }
            float max_y = cbox.content_box.y;
            for (const float cyv : col_cursor_y) max_y = std::max(max_y, cyv);
            out_used_height =
                model.placed.empty() ? 0.0F : std::max(0.0F, (max_y - model.row_gap) - cbox.content_box.y);
            return;
        }
        if (cex->grid_cols_masonry && num_rows > 0U) {
            const float eff_rh = has_definite_height
                                     ? content_height
                                     : (opts.viewport_height_px > 0.0F
                                            ? opts.viewport_height_px
                                            : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT));
            std::vector<float> rh_vec(num_rows, 0.0F);
            float fixed_h = model.row_gap * static_cast<float>(num_rows > 1U ? num_rows - 1U : 0U);
            float tot_fr = 0.0F;
            for (size_t r = 0U; r < num_rows; ++r) {
                const float fw = track_fr(model.rows[r]);
                if (fw > 0.0F) tot_fr += fw;
                else {
                    rh_vec[r] = eval_track_min_px(model.rows[r], eff_rh, 0.0F, 0.0F);
                    fixed_h += rh_vec[r];
                }
            }
            const float fr_px = tot_fr > kEps ? (std::max(0.0F, eff_rh - fixed_h) / tot_fr) : 0.0F;
            for (size_t r = 0U; r < num_rows; ++r) {
                const float fw = track_fr(model.rows[r]);
                if (fw > 0.0F) rh_vec[r] = fw * fr_px;
            }
            std::vector<float> ry_vec(num_rows, cbox.content_box.y);
            for (size_t r = 1U; r < num_rows; ++r) {
                ry_vec[r] = ry_vec[r - 1U] + rh_vec[r - 1U] + model.row_gap;
            }
            std::vector<float> row_cursor_x(num_rows, cbox.content_box.x);
            for (const GridPlacedItem& gi : model.placed) {
                const size_t sp = std::min(gi.row_span, num_rows);
                size_t best_r = std::min(gi.row, num_rows - sp);
                if (tree->boxes[gi.box].style.grid_row_start == 0 &&
                    tree->boxes[gi.box].style.grid_row_end == 0) {
                    float best_x = kInfinitySize;
                    for (size_t r = 0U; r + sp <= num_rows; ++r) {
                        float mx = 0.0F;
                        for (size_t k = 0U; k < sp; ++k) mx = std::max(mx, row_cursor_x[r + k]);
                        if (mx < best_x - kEps) {
                            best_x = mx;
                            best_r = r;
                        }
                    }
                }
                float span_h = model.row_gap * static_cast<float>(sp > 1U ? sp - 1U : 0U);
                for (size_t k = 0U; k < sp; ++k) span_h += rh_vec[best_r + k];
                float start_x = cbox.content_box.x;
                for (size_t k = 0U; k < sp; ++k) start_x = std::max(start_x, row_cursor_x[best_r + k]);

                FloatTracker fl_m;
                tree->boxes[gi.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
                layout_box_node(tree, styles, gi.box, content_width, span_h, false, opts, depth + 1U,
                                &fl_m, 0.0F, nullptr);
                const BoxRecord& done = tree->boxes[gi.box];
                const float dst_x = start_x + done.margin.left;
                const float dst_y = ry_vec[best_r] + done.margin.top;
                shift_box_subtree(tree, gi.box, dst_x - done.border_box.x, dst_y - done.border_box.y);
                const float next_x =
                    start_x + done.border_box.width + done.margin.left + done.margin.right + model.col_gap;
                for (size_t k = 0U; k < sp; ++k) row_cursor_x[best_r + k] = next_x;
            }
            float tot_rh = model.row_gap * static_cast<float>(num_rows > 1U ? num_rows - 1U : 0U);
            for (const float hv : rh_vec) tot_rh += hv;
            out_used_height = tot_rh;
            return;
        }
    }

    if (cex != nullptr && is_vertical_writing_mode(cex->writing_mode) && !model.placed.empty()) {
        /* CSS Writing Modes §3 & CSS Grid §5: inline-axis columns run vertically (Y), block-axis rows run horizontally (X) */
        const bool vert_rl = is_vertical_rl_order(cex->writing_mode);
        const float eff_il_h = has_definite_height
                                   ? content_height
                                   : (opts.viewport_height_px > 0.0F
                                          ? opts.viewport_height_px
                                          : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT));
        std::vector<float> col_il_h(num_cols, 0.0F);
        float fixed_il_h = model.col_gap * static_cast<float>(num_cols > 1U ? num_cols - 1U : 0U);
        float tot_fr = 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            const float fw = track_fr(model.cols[c]);
            if (fw > 0.0F) tot_fr += fw;
            else {
                const float hv = eval_track_min_px(model.cols[c], eff_il_h, 0.0F, 0.0F);
                col_il_h[c] = hv;
                fixed_il_h += hv;
            }
        }
        const float fr_px = tot_fr > kEps ? (std::max(0.0F, eff_il_h - fixed_il_h) / tot_fr) : 0.0F;
        for (size_t c = 0U; c < num_cols; ++c) {
            const float fw = track_fr(model.cols[c]);
            if (fw > 0.0F) col_il_h[c] = std::max(col_il_h[c], fw * fr_px);
        }
        std::vector<float> row_blk_w(num_rows, 0.0F);
        for (size_t r = 0U; r < num_rows; ++r) {
            if (track_fr(model.rows[r]) <= 0.0F) {
                row_blk_w[r] = eval_track_min_px(model.rows[r], content_width, 0.0F, 0.0F);
            }
        }
        for (const GridPlacedItem& gi : model.placed) {
            float cell_il_h = model.col_gap * static_cast<float>(gi.col_span > 1U ? gi.col_span - 1U : 0U);
            for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) cell_il_h += col_il_h[c];
            float cell_blk_w = model.row_gap * static_cast<float>(gi.row_span > 1U ? gi.row_span - 1U : 0U);
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) cell_blk_w += row_blk_w[r];
            FloatTracker fl_v;
            tree->boxes[gi.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
            layout_box_node(tree, styles, gi.box, cell_blk_w > 0.0F ? cell_blk_w : content_width,
                            cell_il_h, cell_blk_w > 0.0F, opts, depth + 1U, &fl_v, 0.0F, nullptr);
            const BoxRecord& done = tree->boxes[gi.box];
            const float need_w = done.border_box.width + done.margin.left + done.margin.right;
            const float need_h = done.border_box.height + done.margin.top + done.margin.bottom;
            if (gi.row_span == 1U && model.rows[gi.row].min_len.unit != GRAVITY_LEN_PX) {
                row_blk_w[gi.row] = std::max(row_blk_w[gi.row], need_w);
            }
            if (gi.col_span == 1U && track_fr(model.cols[gi.col]) <= 0.0F &&
                model.cols[gi.col].min_len.unit != GRAVITY_LEN_PX) {
                col_il_h[gi.col] = std::max(col_il_h[gi.col], need_h);
            }
        }
        float fixed_rw = model.row_gap * static_cast<float>(num_rows > 1U ? num_rows - 1U : 0U);
        float fr_row = 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) fr_row += fw;
            else fixed_rw += row_blk_w[r];
        }
        const float px_fr_r = fr_row > kEps ? (std::max(0.0F, content_width - fixed_rw) / fr_row) : 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) row_blk_w[r] = std::max(row_blk_w[r], fw * px_fr_r);
        }
        std::vector<float> col_y_v(num_cols, cbox.content_box.y);
        for (size_t c = 1U; c < num_cols; ++c) col_y_v[c] = col_y_v[c - 1U] + col_il_h[c - 1U] + model.col_gap;
        std::vector<float> row_x_v(num_rows, cbox.content_box.x);
        if (vert_rl) {
            float rx_cur = cbox.content_box.x + content_width;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (r > 0U) rx_cur -= model.row_gap;
                rx_cur -= row_blk_w[r];
                row_x_v[r] = rx_cur;
            }
        } else {
            for (size_t r = 1U; r < num_rows; ++r) row_x_v[r] = row_x_v[r - 1U] + row_blk_w[r - 1U] + model.row_gap;
        }
        for (const GridPlacedItem& gi : model.placed) {
            const BoxRecord& b = tree->boxes[gi.box];
            const float px = row_x_v[gi.row] + b.margin.left;
            const float py = col_y_v[gi.col] + b.margin.top;
            shift_box_subtree(tree, gi.box, px - b.border_box.x, py - b.border_box.y);
        }
        float tot_y_h = model.col_gap * static_cast<float>(num_cols > 1U ? num_cols - 1U : 0U);
        for (const float hv : col_il_h) tot_y_h += hv;
        out_used_height = tot_y_h;
        return;
    }

    auto grid_item_contribs = [&](const GridPlacedItem& gi,
                                  float& out_minimum,
                                  float& out_min_content,
                                  float& out_max_content) noexcept {
        const BoxRecord& gb = tree->boxes[gi.box];
        const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
        const GravityEdgeSizes gim = resolve_edges_px(gb.style.margin, content_width);
        const float mw = gim.left + gim.right;
        out_min_content = gi.intr.min_content_width + mw;
        out_max_content = gi.intr.max_content_width + mw;

        const bool ov_x_clips =
            (gb.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE) ||
            (gex != nullptr && gex->overflow_x != GRAVITY_OVERFLOW_VISIBLE);
        const bool unspec_min_w =
            (gb.style.min_width.unit == GRAVITY_LEN_AUTO || gb.style.min_width.unit == GRAVITY_LEN_NONE ||
             gex == nullptr || !gex->has_explicit_min_width);
        if (!unspec_min_w) {
            if (gb.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT) {
                out_minimum = out_min_content;
            } else if (gb.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
                       gb.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT) {
                out_minimum = out_max_content;
            } else {
                const GravityEdgeSizes gp = resolve_edges_px(gb.style.padding, content_width);
                const GravityEdgeSizes gbr = resolve_edges_px(gb.style.border_width, content_width);
                const float hchr = gp.left + gp.right + gbr.left + gbr.right;
                float mv = resolve_box_prop_px(tree, gi.box, "min-width", gb.style.min_width,
                                               content_width, 0.0F);
                if (gb.style.box_sizing != GRAVITY_BOX_SIZING_BORDER_BOX) mv += hchr;
                out_minimum = std::max(0.0F, mv + mw);
            }
        } else if (ov_x_clips && gb.style.width.unit != GRAVITY_LEN_PX) {
            const GravityEdgeSizes gp = resolve_edges_px(gb.style.padding, content_width);
            const GravityEdgeSizes gbr = resolve_edges_px(gb.style.border_width, content_width);
            out_minimum = gp.left + gp.right + gbr.left + gbr.right + mw;
        } else {
            out_minimum = out_min_content;
        }
    };

    std::vector<float> col_widths(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);
    std::vector<bool> col_lim_inf(num_cols, false);
    std::vector<float> col_fc_cap(num_cols, kInfinitySize);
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

    auto is_fixed_len = [](GravityCssLength l) noexcept -> bool {
        return l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC;
    };
    /* CSS Grid Level 2 §2.5: Collect intrinsic subgrid column contributions onto parent columns */
    std::vector<float> subgrid_col_min(num_cols, 0.0F);
    std::vector<float> subgrid_col_max(num_cols, 0.0F);
    for (const GridPlacedItem& gi : model.placed) {
        const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
        if (gex == nullptr || !gex->grid_is_subgrid_cols || gi.col_span == 0U) continue;
        SubgridAxisOverride probe_ov;
        probe_ov.has_cols = true;
        probe_ov.col_widths.assign(gi.col_span, 0.0F);
        probe_ov.has_col_gap = true;
        probe_ov.col_gap = model.col_gap;
        tree->subgrid_overrides[gi.box] = probe_ov;
        GridModel sg_model;
        build_grid_model(tree, styles, gi.box, 0.0F, 0.0F, opts, false, sg_model);
        tree->subgrid_overrides.erase(gi.box);

        const BoxRecord& sgb = tree->boxes[gi.box];
        const GravityEdgeSizes sgp = resolve_edges_px(sgb.style.padding, content_width);
        const GravityEdgeSizes sgb_e = resolve_edges_px(sgb.style.border_width, content_width);
        const GravityEdgeSizes sgm = resolve_edges_px(sgb.style.margin, content_width);
        const float start_extra = sgp.left + sgb_e.left + sgm.left;
        const float end_extra = sgp.right + sgb_e.right + sgm.right;
        for (const GridPlacedItem& sgi : sg_model.placed) {
            if (sgi.col_span != 1U || sgi.col >= gi.col_span) continue;
            const size_t pc = gi.col + sgi.col;
            if (pc >= num_cols) continue;
            const GravityEdgeSizes sim = resolve_edges_px(tree->boxes[sgi.box].style.margin, content_width);
            float mn_c = sgi.intr.min_content_width + sim.left + sim.right;
            float mx_c = sgi.intr.max_content_width + sim.left + sim.right;
            if (sgi.col == 0U) { mn_c += start_extra; mx_c += start_extra; }
            if (sgi.col + 1U == gi.col_span) { mn_c += end_extra; mx_c += end_extra; }
            subgrid_col_min[pc] = std::max(subgrid_col_min[pc], mn_c);
            subgrid_col_max[pc] = std::max(subgrid_col_max[pc], mx_c);
        }
    }

    float total_fr_col = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
        const GridTrackSpec& tr = model.cols[c];
        const GravityCssLength mn_fn = effective_min_len(tr);
        const GravityCssLength mx_fn = effective_max_len(tr);
        if (is_fit_content_track(tr)) {
            col_fc_cap[c] = std::max(0.0F, resolve_length_px(tr.max_len, content_width, kInfinitySize));
        }
        float c_min = subgrid_col_min[c], c_mc = subgrid_col_min[c], c_mxc = subgrid_col_max[c];
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.col == c && gi.col_span == 1U) {
                const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
                if (gex != nullptr && gex->grid_is_subgrid_cols) continue;
                float i_min = 0.0F, i_mc = 0.0F, i_mxc = 0.0F;
                grid_item_contribs(gi, i_min, i_mc, i_mxc);
                c_min = std::max(c_min, i_min);
                c_mc = std::max(c_mc, i_mc);
                c_mxc = std::max(c_mxc, i_mxc);
            }
        }
        if (is_fixed_len(mn_fn)) {
            col_widths[c] = std::max(0.0F, resolve_length_px(mn_fn, content_width, 0.0F));
        } else if (mn_fn.unit == GRAVITY_LEN_MIN_CONTENT) {
            col_widths[c] = c_mc;
        } else if (mn_fn.unit == GRAVITY_LEN_MAX_CONTENT) {
            col_widths[c] = c_mxc;
        } else if (mn_fn.unit == GRAVITY_LEN_AUTO) {
            col_widths[c] = c_min;
        } else {
            col_widths[c] = 0.0F;
        }
        const float fw = track_fr(tr);
        if (fw > 0.0F) {
            total_fr_col += fw;
            col_max[c] = col_widths[c];
            col_lim_inf[c] = true;
        } else if (is_fixed_len(mx_fn)) {
            col_max[c] = std::max(col_widths[c], resolve_length_px(mx_fn, content_width, 0.0F));
            col_lim_inf[c] = false;
        } else {
            float intr_lim = 0.0F;
            if (mx_fn.unit == GRAVITY_LEN_MIN_CONTENT) intr_lim = c_mc;
            else if (mx_fn.unit == GRAVITY_LEN_MAX_CONTENT || mx_fn.unit == GRAVITY_LEN_AUTO) {
                intr_lim = std::min(c_mxc, col_fc_cap[c]);
            }
            col_max[c] = std::max(col_widths[c], intr_lim);
            col_lim_inf[c] = (c_mc == 0.0F && c_mxc == 0.0F && col_widths[c] == 0.0F);
        }
    }

    /* CSS Grid §11.5.2: Distribute spanning item intrinsic contributions in span-count batches. */
    size_t max_col_span = 1U;
    for (const GridPlacedItem& gi : model.placed) {
        max_col_span = std::max(max_col_span, gi.col_span);
    }
    std::vector<float> planned(num_cols, 0.0F);
    for (size_t span_sz = 2U; span_sz <= max_col_span; ++span_sz) {
        auto run_span_batch = [&](auto contrib_selector, auto track_pred, bool into_limit) {
            std::fill(planned.begin(), planned.end(), 0.0F);
            for (const GridPlacedItem& gi : model.placed) {
                if (gi.col_span != span_sz) continue;
                float i_min = 0.0F, i_mc = 0.0F, i_mxc = 0.0F;
                grid_item_contribs(gi, i_min, i_mc, i_mxc);
                const float req = contrib_selector(i_min, i_mc, i_mxc);

                size_t sp_gaps = 0U;
                bool prev_act = false;
                float cur_sum = 0.0F;
                std::vector<size_t> elig;
                for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                    if (col_collapsed[c]) continue;
                    if (prev_act) ++sp_gaps;
                    prev_act = true;
                    const float cur_v = into_limit ? (col_lim_inf[c] ? col_widths[c] : col_max[c])
                                                   : col_widths[c];
                    cur_sum += cur_v;
                    if (track_pred(c, model.cols[c])) elig.push_back(c);
                }
                cur_sum += model.col_gap * static_cast<float>(sp_gaps);
                float rem = std::max(0.0F, req - cur_sum);
                if (rem <= kEps || elig.empty()) continue;

                std::vector<float> add(elig.size(), 0.0F);
                std::vector<bool> frozen(elig.size(), false);
                while (rem > kEps) {
                    size_t active_k = 0U;
                    for (size_t ei = 0U; ei < elig.size(); ++ei) {
                        if (!frozen[ei]) ++active_k;
                    }
                    if (active_k == 0U) break;
                    const float share = rem / static_cast<float>(active_k);
                    float next_rem = 0.0F;
                    bool hit_cap = false;
                    for (size_t ei = 0U; ei < elig.size(); ++ei) {
                        if (frozen[ei]) continue;
                        const size_t c = elig[ei];
                        const float cur_v =
                            into_limit ? (col_lim_inf[c] ? col_widths[c] : col_max[c]) : col_widths[c];
                        const float cap_v = into_limit ? col_fc_cap[c] : col_max[c];
                        const bool has_cap = into_limit ? is_fit_content_track(model.cols[c])
                                                        : (!col_lim_inf[c]);
                        const float avail_room = has_cap ? std::max(0.0F, cap_v - (cur_v + add[ei]))
                                                         : kInfinitySize;
                        if (has_cap && share >= avail_room - kEps) {
                            add[ei] += avail_room;
                            next_rem += std::max(0.0F, share - avail_room);
                            frozen[ei] = true;
                            hit_cap = true;
                        } else {
                            add[ei] += share;
                        }
                    }
                    rem = hit_cap ? next_rem : 0.0F;
                }
                for (size_t ei = 0U; ei < elig.size(); ++ei) {
                    planned[elig[ei]] = std::max(planned[elig[ei]], add[ei]);
                }
            }
            for (size_t c = 0U; c < num_cols; ++c) {
                if (planned[c] > kEps) {
                    if (into_limit) {
                        const float base_l = col_lim_inf[c] ? col_widths[c] : col_max[c];
                        col_max[c] = std::max(col_widths[c], base_l + planned[c]);
                        col_lim_inf[c] = false;
                    } else {
                        col_widths[c] += planned[c];
                        if (!col_lim_inf[c] && col_max[c] < col_widths[c]) col_max[c] = col_widths[c];
                    }
                }
            }
        };

        auto is_intr_min = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
            const auto u = effective_min_len(tr).unit;
            return u == GRAVITY_LEN_AUTO || u == GRAVITY_LEN_MIN_CONTENT || u == GRAVITY_LEN_MAX_CONTENT;
        };
        auto is_mc_or_mxc_min = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
            const auto u = effective_min_len(tr).unit;
            return u == GRAVITY_LEN_MIN_CONTENT || u == GRAVITY_LEN_MAX_CONTENT;
        };
        auto is_mxc_min = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
            return effective_min_len(tr).unit == GRAVITY_LEN_MAX_CONTENT;
        };
        auto is_intr_max = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
            const auto u = effective_max_len(tr).unit;
            return track_fr(tr) <= 0.0F &&
                   (u == GRAVITY_LEN_MIN_CONTENT || u == GRAVITY_LEN_MAX_CONTENT || u == GRAVITY_LEN_AUTO);
        };
        auto is_mxc_or_auto_max = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
            const auto u = effective_max_len(tr).unit;
            return track_fr(tr) <= 0.0F && (u == GRAVITY_LEN_MAX_CONTENT || u == GRAVITY_LEN_AUTO);
        };

        run_span_batch([](float i_min, float, float) { return i_min; }, is_intr_min, false);
        run_span_batch([](float, float i_mc, float) { return i_mc; }, is_mc_or_mxc_min, false);
        run_span_batch([](float, float, float i_mxc) { return i_mxc; }, is_mxc_min, false);
        for (size_t c = 0U; c < num_cols; ++c) {
            if (!col_lim_inf[c] && col_max[c] < col_widths[c]) col_max[c] = col_widths[c];
        }
        run_span_batch([](float, float i_mc, float) { return i_mc; }, is_intr_max, true);
        run_span_batch([](float, float, float i_mxc) { return i_mxc; }, is_mxc_or_auto_max, true);
    }

    float fixed_cols_w = model.col_gap * static_cast<float>(active_col_gaps);
    for (size_t c = 0U; c < num_cols; ++c) {
        if (!col_collapsed[c] && track_fr(model.cols[c]) <= 0.0F) fixed_cols_w += col_widths[c];
    }

    /* CSS Grid §11.6 & §11.7.2: Maximize tracks up to growth limit, then stretch `auto` tracks */
    float avail_expand = std::max(0.0F, content_width - fixed_cols_w);
    if (total_fr_col <= kEps && avail_expand > kEps) {
        while (avail_expand > kEps) {
            size_t grow_cnt = 0U;
            float min_headroom = kInfinitySize;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!col_collapsed[c] && !col_lim_inf[c] && col_max[c] > col_widths[c] + kEps) {
                    ++grow_cnt;
                    min_headroom = std::min(min_headroom, col_max[c] - col_widths[c]);
                }
            }
            if (grow_cnt == 0U) break;
            const float step = std::min(min_headroom, avail_expand / static_cast<float>(grow_cnt));
            if (step <= kEps) break;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!col_collapsed[c] && !col_lim_inf[c] && col_max[c] > col_widths[c] + kEps) {
                    const float add = std::min(step, col_max[c] - col_widths[c]);
                    col_widths[c] += add;
                    fixed_cols_w += add;
                    avail_expand -= add;
                }
            }
        }
        if (cbox.style.justify_content == GRAVITY_ALIGN_STRETCH ||
            cbox.style.justify_content == GRAVITY_ALIGN_FLEX_START) {
            size_t auto_cnt = 0U;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!col_collapsed[c] && !is_fit_content_track(model.cols[c]) &&
                    effective_max_len(model.cols[c]).unit == GRAVITY_LEN_AUTO) {
                    ++auto_cnt;
                }
            }
            if (auto_cnt > 0U && avail_expand > kEps) {
                const float add = avail_expand / static_cast<float>(auto_cnt);
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (!col_collapsed[c] && !is_fit_content_track(model.cols[c]) &&
                        effective_max_len(model.cols[c]).unit == GRAVITY_LEN_AUTO) {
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
        compute_just_offsets(cbox.style.justify_content, false, content_width - total_cols_used,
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
    std::vector<float> row_unspanned_floor(num_rows, 0.0F);
    std::vector<GridPlacedItem> pass1_spanners;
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

        const GravityCssAlign raw_a =
            ib.style.has_align_self ? ib.style.align_self : cbox.style.align_items;
        const uint8_t a_flags =
            ib.style.has_align_self ? (iex != nullptr ? iex->align_self_flags : 0U) : default_align_flags;
        const bool has_v_auto_m = (ib.style.margin.top.unit == GRAVITY_LEN_AUTO ||
                                   ib.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
        const GravityCssAlign a_align =
            resolve_grid_item_align(raw_a, a_flags, ib.has_intrinsic_hint, has_v_auto_m);
        const bool item_auto_h =
            (ib.style.height.unit == GRAVITY_LEN_AUTO || ib.style.height.unit == GRAVITY_LEN_NONE);
        const GravityCssLength saved_ih = ib.style.height;
        if (rows_def && a_align == GRAVITY_ALIGN_STRETCH && item_auto_h && !ib.has_intrinsic_hint &&
            (ib.kind == GRAVITY_BOX_GRID || ib.kind == GRAVITY_BOX_FLEX)) {
            const GravityEdgeSizes ipd = resolve_edges_px(ib.style.padding, cell_w);
            const GravityEdgeSizes ibr = resolve_edges_px(ib.style.border_width, cell_w);
            const GravityEdgeSizes img = resolve_edges_px(ib.style.margin, cell_w);
            const float vch = ipd.top + ipd.bottom + ibr.top + ibr.bottom + img.top + img.bottom;
            const float tgt_h = (ib.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                    ? std::max(0.0F, pass1_h - img.top - img.bottom)
                                    : std::max(0.0F, pass1_h - vch);
            ib.style.height = GravityCssLength{GRAVITY_LEN_PX, tgt_h, 0.0F};
        }

        ib.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const bool is_subgrid_child =
            (iex != nullptr && (iex->grid_is_subgrid_cols || iex->grid_is_subgrid_rows));
        if (is_subgrid_child) {
            SubgridAxisOverride sg_ov{};
            sg_ov.has_cols = iex->grid_is_subgrid_cols;
            sg_ov.has_col_gap = true;
            sg_ov.col_gap = model.col_gap;
            sg_ov.has_row_gap = true;
            sg_ov.row_gap = model.row_gap;
            const GravityEdgeSizes sg_pad = resolve_edges_px(ib.style.padding, content_width);
            const GravityEdgeSizes sg_brd = resolve_edges_px(ib.style.border_width, content_width);
            const GravityEdgeSizes sg_mrg = resolve_edges_px(ib.style.margin, content_width);
            if (sg_ov.has_cols) {
                for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                    float w = col_widths[c];
                    if (c == gi.col) w = std::max(0.0F, w - (sg_pad.left + sg_brd.left + sg_mrg.left));
                    if (c + 1U == gi.col + gi.col_span) {
                        w = std::max(0.0F, w - (sg_pad.right + sg_brd.right + sg_mrg.right));
                    }
                    sg_ov.col_widths.push_back(w);
                }
            }
            if (iex->grid_is_subgrid_rows && rows_def) {
                sg_ov.has_rows = true;
                for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                    float h = row_heights[r];
                    if (r == gi.row) h = std::max(0.0F, h - (sg_pad.top + sg_brd.top + sg_mrg.top));
                    if (r + 1U == gi.row + gi.row_span) {
                        h = std::max(0.0F, h - (sg_pad.bottom + sg_brd.bottom + sg_mrg.bottom));
                    }
                    sg_ov.row_heights.push_back(h);
                }
            }
            tree->subgrid_overrides[gi.box] = std::move(sg_ov);
        }
        const bool saved_stretched = ib.is_stretched_grid_item;
        ib.is_stretched_grid_item = (j_align == GRAVITY_ALIGN_STRETCH && item_auto_w);
        FloatTracker fl_tmp;
        layout_box_node(tree, styles, gi.box, cell_w, pass1_h, !shrink_item_w, opts, depth + 1U,
                        &fl_tmp, 0.0F, nullptr);
        if (iex != nullptr && iex->grid_is_subgrid_rows && !rows_def) {
            /* Pull Pass-1 resolved subgrid row tracks into parent row_heights! */
            GridModel child_m;
            build_grid_model(tree, styles, gi.box, cell_w, pass1_h, opts, false, child_m);
            std::vector<float> sg_rh(gi.row_span, 0.0F);
            for (const GridPlacedItem& sgi : child_m.placed) {
                if (sgi.row_span == 1U && sgi.row < gi.row_span) {
                    const BoxRecord& sb = tree->boxes[sgi.box];
                    const float sh = sb.border_box.height + sb.margin.top + sb.margin.bottom;
                    sg_rh[sgi.row] = std::max(sg_rh[sgi.row], sh);
                }
            }
            const BoxRecord& p_done = tree->boxes[gi.box];
            for (size_t r = 0U; r < gi.row_span && (gi.row + r) < num_rows; ++r) {
                float add_chr = 0.0F;
                if (r == 0U) add_chr += p_done.padding.top + p_done.border.top + p_done.margin.top;
                if (r + 1U == gi.row_span) {
                    add_chr += p_done.padding.bottom + p_done.border.bottom + p_done.margin.bottom;
                }
                if (!row_track_is_definite(gi.row + r)) {
                    row_heights[gi.row + r] = std::max(row_heights[gi.row + r], sg_rh[r] + add_chr);
                }
            }
        }
        tree->boxes[gi.box].is_stretched_grid_item = saved_stretched;
        tree->boxes[gi.box].style.height = saved_ih;
        apply_replaced_grid_stretch_width(gi.box, cell_w, j_align);
        const BoxRecord& done_ib = tree->boxes[gi.box];
        const bool ov_y_clips =
            (done_ib.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) ||
            (iex != nullptr && iex->overflow_y != GRAVITY_OVERFLOW_VISIBLE);
        const float min_h_clip_floor =
            (done_ib.padding.top + done_ib.padding.bottom + done_ib.border.top +
             done_ib.border.bottom + done_ib.margin.top + done_ib.margin.bottom);
        float need_h = done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom;
        const bool unspec_min_h =
            (done_ib.style.min_height.unit == GRAVITY_LEN_AUTO ||
             done_ib.style.min_height.unit == GRAVITY_LEN_NONE ||
             iex == nullptr || !iex->has_explicit_min_height);
        if (has_definite_height && !row_track_is_definite(gi.row) && ov_y_clips && unspec_min_h &&
            item_auto_h) {
            need_h = min_h_clip_floor;
        }
        if (gi.row_span == 1U) {
            if (!row_track_is_definite(gi.row)) {
                row_heights[gi.row] = std::max(row_heights[gi.row], need_h);
            }
        } else {
            pass1_spanners.push_back(gi);
        }
    }
    row_unspanned_floor = row_heights;
    for (const GridPlacedItem& gi : pass1_spanners) {
        const BoxRecord& done_ib = tree->boxes[gi.box];
        const float need_h = done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom;
        float spanned_h = model.row_gap * static_cast<float>(gi.row_span - 1U);
        size_t flex_cnt = 0U;
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
            spanned_h += row_heights[r];
            if (!row_track_is_definite(r)) ++flex_cnt;
        }
        if (flex_cnt > 0U && need_h > spanned_h) {
            const float add_each = (need_h - spanned_h) / static_cast<float>(flex_cnt);
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                if (!row_track_is_definite(r)) row_heights[r] += add_each;
            }
        }
    }

    /* CSS Grid §11.7: Expand indefinite-height fr rows using max(track_size / fr) */
    if (!has_definite_height && num_rows > 0U) {
        float used_fr_row = 0.0F;
        bool has_any_fr_row = false;
        for (size_t r = 0U; r < num_rows; ++r) {
            const float fw = track_fr(model.rows[r]);
            if (fw > kEps) {
                has_any_fr_row = true;
                used_fr_row = std::max(used_fr_row, row_heights[r] / fw);
            }
        }
        if (has_any_fr_row) {
            for (const GridPlacedItem& gi : model.placed) {
                if (gi.row_span <= 1U) continue;
                const BoxRecord& done_ib = tree->boxes[gi.box];
                const float need_h = done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom;
                float non_fr_sum = model.row_gap * static_cast<float>(gi.row_span - 1U);
                float span_fr = 0.0F;
                for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                    const float fw = track_fr(model.rows[r]);
                    if (fw > kEps) span_fr += fw;
                    else non_fr_sum += row_heights[r];
                }
                if (span_fr > kEps) {
                    used_fr_row = std::max(used_fr_row, std::max(0.0F, need_h - non_fr_sum) / span_fr);
                }
            }
            for (size_t r = 0U; r < num_rows; ++r) {
                const float fw = track_fr(model.rows[r]);
                if (fw > kEps) row_heights[r] = std::max(row_heights[r], fw * used_fr_row);
            }
        }
    }

    float indef_resolved_total_h = -1.0F;
    if (!has_definite_height && num_rows > 0U) {
        bool has_pct_row = false;
        for (size_t r = 0U; r < num_rows; ++r) {
            const GridTrackSpec& tr = model.rows[r];
            if (!tr.is_minmax &&
                (tr.min_len.unit == GRAVITY_LEN_PERCENT || tr.min_len.unit == GRAVITY_LEN_CALC)) {
                has_pct_row = true;
                break;
            }
        }
        if (has_pct_row) {
            float est_h = model.row_gap * static_cast<float>(num_rows > 0U ? num_rows - 1U : 0U);
            for (const float rh : row_heights) est_h += rh;
            if (est_h > 0.0F) {
                indef_resolved_total_h = est_h;
                for (size_t r = 0U; r < num_rows; ++r) {
                    const GridTrackSpec& tr = model.rows[r];
                    if (!tr.is_minmax &&
                        (tr.min_len.unit == GRAVITY_LEN_PERCENT || tr.min_len.unit == GRAVITY_LEN_CALC)) {
                        row_heights[r] = eval_track_min_px(tr, est_h, 0.0F, 0.0F);
                    }
                }
                for (const GridPlacedItem& gi : model.placed) {
                    if (gi.row_span <= 1U) continue;
                    const BoxRecord& done_ib = tree->boxes[gi.box];
                    const float need_h =
                        done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom;
                    float spanned_h = model.row_gap * static_cast<float>(gi.row_span - 1U);
                    size_t nonpct_cnt = 0U;
                    for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                        spanned_h += row_heights[r];
                        const GridTrackSpec& tr = model.rows[r];
                        if (!row_track_is_definite(r) &&
                            tr.min_len.unit != GRAVITY_LEN_PERCENT &&
                            tr.min_len.unit != GRAVITY_LEN_CALC) {
                            ++nonpct_cnt;
                        }
                    }
                    if (nonpct_cnt > 0U && need_h > spanned_h) {
                        const float add_each = (need_h - spanned_h) / static_cast<float>(nonpct_cnt);
                        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                            const GridTrackSpec& tr = model.rows[r];
                            if (!row_track_is_definite(r) &&
                                tr.min_len.unit != GRAVITY_LEN_PERCENT &&
                                tr.min_len.unit != GRAVITY_LEN_CALC) {
                                row_heights[r] += add_each;
                            }
                        }
                    }
                }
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
    const bool has_target_row_stretch_h = has_definite_height || (indef_resolved_total_h > 0.0F);
    const float target_row_total_h = has_definite_height ? content_height : indef_resolved_total_h;
    if (has_target_row_stretch_h && target_row_total_h > total_tracks_h && num_rows > 0U) {
        if (cbox.style.align_content == GRAVITY_ALIGN_STRETCH) {
            size_t stretch_row_cnt = 0U;
            for (size_t r = 0U; r < num_rows; ++r) {
                const bool pct_r = (model.rows[r].min_len.unit == GRAVITY_LEN_PERCENT ||
                                    model.rows[r].min_len.unit == GRAVITY_LEN_CALC);
                if (track_fr(model.rows[r]) <= 0.0F && model.rows[r].max_len.unit == GRAVITY_LEN_AUTO &&
                    (!pct_r || has_definite_height)) {
                    ++stretch_row_cnt;
                }
            }
            if (stretch_row_cnt > 0U) {
                const float add_r =
                    (target_row_total_h - total_tracks_h) / static_cast<float>(stretch_row_cnt);
                for (size_t r = 0U; r < num_rows; ++r) {
                    const bool pct_r = (model.rows[r].min_len.unit == GRAVITY_LEN_PERCENT ||
                                        model.rows[r].min_len.unit == GRAVITY_LEN_CALC);
                    if (track_fr(model.rows[r]) <= 0.0F &&
                        model.rows[r].max_len.unit == GRAVITY_LEN_AUTO &&
                        (!pct_r || has_definite_height)) {
                        row_heights[r] += add_r;
                    }
                }
            }
        } else if (has_definite_height) {
            compute_just_offsets(cbox.style.align_content, false, content_height - total_tracks_h, num_rows,
                                 model.row_gap, extra_row_start, extra_row_step);
        }
    }

    std::vector<float> row_y(num_rows, cbox.content_box.y + extra_row_start);
    auto recompute_row_y = [&]() noexcept {
        if (num_rows == 0U) return;
        row_y[0] = cbox.content_box.y + extra_row_start;
        for (size_t r = 1U; r < num_rows; ++r) {
            row_y[r] = row_y[r - 1U] + row_heights[r - 1U] + extra_row_step;
        }
    };
    recompute_row_y();

    struct GridAlignCache {
        GravityCssAlign j_align = GRAVITY_ALIGN_STRETCH;
        GravityCssAlign a_align = GRAVITY_ALIGN_STRETCH;
        uint8_t a_flags = 0U;
        size_t share_row = 0U;
        bool is_baseline = false;
        bool is_last_baseline = false;
        bool is_orth_baseline = false;
        float baseline_from_item_top = 0.0F;
        float cell_w = 0.0F;
        float cell_h = 0.0F;
    };
    std::vector<GridAlignCache> item_aligns(model.placed.size());
    std::vector<float> first_row_max_base(num_rows, 0.0F);
    std::vector<bool> first_row_has_base(num_rows, false);
    std::vector<float> last_row_max_base(num_rows, 0.0F);
    std::vector<bool> last_row_has_base(num_rows, false);
    std::vector<float> first_orth_max_base(num_rows, 0.0F);
    std::vector<bool> first_orth_has_base(num_rows, false);
    std::vector<float> last_orth_max_base(num_rows, 0.0F);
    std::vector<bool> last_orth_has_base(num_rows, false);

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
        GravityCssAlign a_align =
            resolve_grid_item_align(raw_a, a_flags, b.has_intrinsic_hint, has_v_auto_m);
        if (a_align == GRAVITY_ALIGN_BASELINE && has_v_auto_m) a_align = GRAVITY_ALIGN_FLEX_START;

        const float cell_w = span_width_cols(gi.col, gi.col_span);
        float cell_h = extra_row_step * static_cast<float>(gi.row_span > 0U ? gi.row_span - 1U : 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) cell_h += row_heights[r];

        const bool pct_h_dep =
            (b.style.height.unit == GRAVITY_LEN_PERCENT || b.style.height.unit == GRAVITY_LEN_CALC ||
             b.style.min_height.unit == GRAVITY_LEN_PERCENT ||
             b.style.max_height.unit == GRAVITY_LEN_PERCENT);
        const bool item_auto_h =
            (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE);
        const bool stretch_container_relayout =
            (a_align == GRAVITY_ALIGN_STRETCH && item_auto_h && !b.has_intrinsic_hint &&
             (b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_FLEX));
        const bool is_sg_row_pass2 = (iex != nullptr && iex->grid_is_subgrid_rows);
        if ((pct_h_dep || stretch_container_relayout || is_sg_row_pass2) &&
            (is_sg_row_pass2 || std::fabs(cell_h - item_pass1_avail_h[gi_idx]) > kEps) &&
            cell_h > 0.0F) {
            if (is_sg_row_pass2) {
                auto& sg_ov = tree->subgrid_overrides[gi.box];
                sg_ov.has_rows = true;
                sg_ov.row_heights.clear();
                const GravityEdgeSizes sgp = resolve_edges_px(b.style.padding, content_width);
                const GravityEdgeSizes sgb = resolve_edges_px(b.style.border_width, content_width);
                const GravityEdgeSizes sgm = resolve_edges_px(b.style.margin, content_width);
                for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                    float h = row_heights[r];
                    if (r == gi.row) h = std::max(0.0F, h - (sgp.top + sgb.top + sgm.top));
                    if (r + 1U == gi.row + gi.row_span) {
                        h = std::max(0.0F, h - (sgp.bottom + sgb.bottom + sgm.bottom));
                    }
                    sg_ov.row_heights.push_back(h);
                }
            }
            const bool item_auto_w =
                (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
            const bool shrink_item_w = (j_align != GRAVITY_ALIGN_STRETCH && item_auto_w);
            const GravityCssLength saved_h2 = b.style.height;
            if (stretch_container_relayout) {
                const GravityEdgeSizes ipd = resolve_edges_px(b.style.padding, cell_w);
                const GravityEdgeSizes ibr = resolve_edges_px(b.style.border_width, cell_w);
                const GravityEdgeSizes img = resolve_edges_px(b.style.margin, cell_w);
                const float vch = ipd.top + ipd.bottom + ibr.top + ibr.bottom + img.top + img.bottom;
                const float tgt_h = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                        ? std::max(0.0F, cell_h - img.top - img.bottom)
                                        : std::max(0.0F, cell_h - vch);
                b.style.height = GravityCssLength{GRAVITY_LEN_PX, tgt_h, 0.0F};
            }
            const bool saved_str2 = b.is_stretched_grid_item;
            b.is_stretched_grid_item = (j_align == GRAVITY_ALIGN_STRETCH && item_auto_w);
            b.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
            FloatTracker fl_tmp;
            layout_box_node(tree, styles, gi.box, cell_w, cell_h, !shrink_item_w, opts, depth + 1U,
                            &fl_tmp, 0.0F, nullptr);
            tree->boxes[gi.box].is_stretched_grid_item = saved_str2;
            tree->boxes[gi.box].style.height = saved_h2;
            apply_replaced_grid_stretch_width(gi.box, cell_w, j_align);
        }

        if (a_align == GRAVITY_ALIGN_STRETCH && item_auto_h) {
            const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                                   b.margin.top + b.margin.bottom;
            const float stretch_h = clamp_dimension_box(tree, gi.box, false, std::max(0.0F, cell_h - v_chrome),
                                                        b.style.min_height, b.style.max_height, cell_h, nullptr);
            const bool ov_y_clips =
                (b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) ||
                (iex != nullptr && iex->overflow_y != GRAVITY_OVERFLOW_VISIBLE);
            if (b.has_intrinsic_hint || ov_y_clips) {
                b.content_box.height = stretch_h;
            } else {
                b.content_box.height = std::max(b.content_box.height, stretch_h);
            }
            update_border_box_from_content(b);
        }

        GridAlignCache& ac = item_aligns[gi_idx];
        ac.j_align = j_align;
        ac.a_align = a_align;
        ac.a_flags = a_flags;
        ac.cell_w = cell_w;
        ac.cell_h = cell_h;
        if (a_align == GRAVITY_ALIGN_BASELINE && num_rows > 0U) {
            const bool item_vert = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
            const bool cont_vert = (cex != nullptr && is_vertical_writing_mode(cex->writing_mode));
            ac.is_baseline = true;
            ac.is_last_baseline = ((a_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
            ac.is_orth_baseline = (item_vert != cont_vert);
            ac.share_row = ac.is_last_baseline ? std::min(num_rows - 1U, gi.row + gi.row_span - 1U)
                                               : std::min(num_rows - 1U, gi.row);
            ac.baseline_from_item_top =
                b.margin.top +
                (ac.is_orth_baseline
                     ? (b.border_box.height * kHalf)
                     : compute_box_baseline_offset(tree, gi.box, ac.is_last_baseline, nullptr));
            const float base_in_share_row =
                (row_y[gi.row] - row_y[ac.share_row]) + ac.baseline_from_item_top;
            auto& max_arr = ac.is_orth_baseline
                                ? (ac.is_last_baseline ? last_orth_max_base : first_orth_max_base)
                                : (ac.is_last_baseline ? last_row_max_base : first_row_max_base);
            auto& has_arr = ac.is_orth_baseline
                                ? (ac.is_last_baseline ? last_orth_has_base : first_orth_has_base)
                                : (ac.is_last_baseline ? last_row_has_base : first_row_has_base);
            max_arr[ac.share_row] = has_arr[ac.share_row]
                                        ? std::max(max_arr[ac.share_row], base_in_share_row)
                                        : base_in_share_row;
            has_arr[ac.share_row] = true;
        }
    }

    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        const BoxRecord& b = tree->boxes[gi.box];
        const GridAlignCache& ac = item_aligns[gi_idx];
        if (!ac.is_baseline) continue;
        const float base_in_share_row =
            (row_y[gi.row] - row_y[ac.share_row]) + ac.baseline_from_item_top;
        const float group_max =
            ac.is_orth_baseline
                ? (ac.is_last_baseline ? last_orth_max_base[ac.share_row]
                                       : first_orth_max_base[ac.share_row])
                : (ac.is_last_baseline ? last_row_max_base[ac.share_row]
                                       : first_row_max_base[ac.share_row]);
        const float dy_cell = std::max(0.0F, group_max - base_in_share_row);
        if (gi.row_span == 1U && !row_track_is_definite(ac.share_row)) {
            const float item_h = b.border_box.height + b.margin.top + b.margin.bottom;
            const float req_h = dy_cell + item_h;
            if (req_h > row_heights[ac.share_row]) {
                float extra_need = req_h - row_heights[ac.share_row];
                row_heights[ac.share_row] = req_h;
                for (const GridPlacedItem& sp : pass1_spanners) {
                    if (extra_need <= kEps) break;
                    if (ac.share_row < sp.row || ac.share_row >= sp.row + sp.row_span) continue;
                    for (size_t r = sp.row; r < sp.row + sp.row_span && r < num_rows && extra_need > kEps; ++r) {
                        if (r == ac.share_row || row_track_is_definite(r)) continue;
                        const float slack = std::max(0.0F, row_heights[r] - row_unspanned_floor[r]);
                        const float take = std::min(extra_need, slack);
                        row_heights[r] -= take;
                        extra_need -= take;
                    }
                }
            }
        }
    }
    recompute_row_y();

    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        BoxRecord& b = tree->boxes[gi.box];
        const GridAlignCache& ac = item_aligns[gi_idx];
        const float cell_w = ac.cell_w;
        float cell_h = extra_row_step * static_cast<float>(gi.row_span > 0U ? gi.row_span - 1U : 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) cell_h += row_heights[r];

        const float item_w = b.border_box.width + b.margin.left + b.margin.right;
        const float item_h = b.border_box.height + b.margin.top + b.margin.bottom;
        float dx_cell = 0.0F;
        if (ac.j_align == GRAVITY_ALIGN_CENTER) dx_cell = std::max(0.0F, cell_w - item_w) * kHalf;
        else if (ac.j_align == GRAVITY_ALIGN_FLEX_END) dx_cell = std::max(0.0F, cell_w - item_w);

        float dy_cell = 0.0F;
        if (ac.a_align == GRAVITY_ALIGN_CENTER) {
            dy_cell = std::max(0.0F, cell_h - item_h) * kHalf;
        } else if (ac.a_align == GRAVITY_ALIGN_FLEX_END) {
            dy_cell = std::max(0.0F, cell_h - item_h);
        } else if (ac.is_baseline) {
            const float base_in_share_row =
                (row_y[gi.row] - row_y[ac.share_row]) + ac.baseline_from_item_top;
            const float group_max =
                ac.is_orth_baseline
                    ? (ac.is_last_baseline ? last_orth_max_base[ac.share_row]
                                           : first_orth_max_base[ac.share_row])
                    : (ac.is_last_baseline ? last_row_max_base[ac.share_row]
                                           : first_row_max_base[ac.share_row]);
            dy_cell = std::max(0.0F, group_max - base_in_share_row);
        }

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
    if (!has_definite_height && indef_resolved_total_h > 0.0F) {
        out_used_height = std::max(out_used_height, indef_resolved_total_h);
    }

    /* Direct abspos children of the grid container (CSS Grid §10.1 & §10.2) */
    const bool grid_is_oof_cb =
        (cbox.style.position != GRAVITY_POSITION_STATIC || cbox.style.transform.has_transform);
    const GravityEdgeSizes cpad = resolve_edges_px(cbox.style.padding, content_width);
    const float grid_content_h = has_definite_height ? content_height : out_used_height;
    const float pad_box_x = cbox.content_box.x - cpad.left;
    const float pad_box_y = cbox.content_box.y - cpad.top;
    const float pad_box_w = content_width + cpad.left + cpad.right;
    const float pad_box_h = grid_content_h + cpad.top + cpad.bottom;
    std::vector<std::pair<GravityBoxId, bool>> grid_oof_targets;
    grid_oof_targets.reserve(model.oof_children.size() + 8U);
    for (const GravityBoxId och : model.oof_children) {
        grid_oof_targets.emplace_back(och, true);
    }
    if (grid_is_oof_cb) {
        for (const GravityBoxId och : tree->deferred_oof_boxes) {
            const BoxRecord& ob = tree->boxes[och];
            if (ob.style.position != GRAVITY_POSITION_ABSOLUTE || ob.parent == container) continue;
            const bool has_placement = (ob.style.grid_col_start != 0 || ob.style.grid_col_end != 0 ||
                                        ob.style.grid_row_start != 0 || ob.style.grid_row_end != 0);
            if (!has_placement) continue;
            GravityBoxId cb_anc = GRAVITY_BOX_INVALID;
            for (GravityBoxId p = ob.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
                const BoxRecord& pb = tree->boxes[p];
                if (pb.style.position != GRAVITY_POSITION_STATIC || pb.style.transform.has_transform) {
                    cb_anc = p;
                    break;
                }
            }
            if (cb_anc == container) {
                grid_oof_targets.emplace_back(och, false);
            }
        }
    }
    for (const auto& oof_entry : grid_oof_targets) {
        const GravityBoxId och = oof_entry.first;
        const bool is_direct_oof = oof_entry.second;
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
        const GravityComputedStyleExt* oex = box_ext(tree, och);
        const bool has_c = (ob.style.grid_col_start != 0 || ob.style.grid_col_end != 0);
        const bool has_r = (ob.style.grid_row_start != 0 || ob.style.grid_row_end != 0);

        auto resolve_oof_range = [](int32_t raw_start, int32_t raw_end, bool end_is_span,
                                    size_t raw_explicit_count, int32_t explicit_offset,
                                    size_t track_count, size_t& out_s, bool& out_vs,
                                    size_t& out_e, bool& out_ve) noexcept {
            const int32_t line_end = static_cast<int32_t>(raw_explicit_count) + 1;
            auto to_shifted_idx = [&](int32_t raw, size_t& out_i) noexcept -> bool {
                int32_t line = raw;
                if (line < 0) line = line_end + line + 1;
                const int32_t shifted = (line - 1) + explicit_offset;
                if (shifted < 0 || static_cast<size_t>(shifted) > track_count) return false;
                out_i = static_cast<size_t>(shifted);
                return true;
            };
            out_s = 0U;
            out_e = track_count;
            out_vs = (raw_start != 0) && to_shifted_idx(raw_start, out_s);
            out_ve = false;
            if (end_is_span && raw_end < 0) {
                const size_t sp = static_cast<size_t>(-raw_end);
                if (out_vs) {
                    out_e = std::min(track_count, out_s + sp);
                    out_ve = true;
                }
            } else if (raw_end != 0) {
                out_ve = to_shifted_idx(raw_end, out_e);
            }
        };
        float area_x = pad_box_x;
        float area_w = pad_box_w;
        if (has_c && num_cols > 0U) {
            size_t s = 0U;
            size_t e = num_cols;
            bool valid_s = false;
            bool valid_e = false;
            const bool c_span = oex != nullptr ? oex->grid_col_end_is_span : (ob.style.grid_col_end < 0);
            resolve_oof_range(ob.style.grid_col_start, ob.style.grid_col_end, c_span,
                              model.explicit_col_count, model.explicit_col_offset, num_cols, s, valid_s,
                              e, valid_e);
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
        float area_y = pad_box_y;
        float area_h = pad_box_h;
        if (has_r && num_rows > 0U) {
            size_t s = 0U;
            size_t e = num_rows;
            bool valid_s = false;
            bool valid_e = false;
            const bool r_span = oex != nullptr ? oex->grid_row_end_is_span : (ob.style.grid_row_end < 0);
            resolve_oof_range(ob.style.grid_row_start, ob.style.grid_row_end, r_span,
                              model.explicit_row_count, model.explicit_row_offset, num_rows, s, valid_s,
                              e, valid_e);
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
        if (is_direct_oof) {
            ob.oof_align_rect = area_r;
            ob.has_oof_align_rect = true;
            ob.static_pos_x = area_x;
            ob.static_pos_y = area_y;
            ob.has_static_pos = true;
        }
    }
}

} /* namespace gravity::layout_internal */
