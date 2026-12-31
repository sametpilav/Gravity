#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

extern "C" bool gravity_css_display_is_legacy_webkit_box(const GravityStyleTree* tree,
                                                         GravityNodeId node);

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kEps = 1e-4F;
constexpr float kInfinitySize = 1e9F;
constexpr std::string_view kAttrContentEditable = "contenteditable";
constexpr std::string_view kAttrValueFalse = "false";
constexpr std::string_view kAttrType = "type";
constexpr std::string_view kAttrValueRange = "range";

/* CSS Sizing 4 §5.1: resolve preferred aspect ratio (`auto && <ratio>` prefers a replaced
 * element's natural aspect ratio when present, whereas bare `<ratio>` overrides it). */
float effective_box_aspect_ratio(const BoxRecord& b,
                                 const GravityComputedStyleExt* ex) noexcept {
    const bool has_nat =
        (b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F);
    const float nat_ratio = has_nat ? (b.intrinsic_hint_w / b.intrinsic_hint_h) : 0.0F;
    if (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F) {
        if (ex->aspect_ratio_auto && has_nat) {
            return nat_ratio;
        }
        return ex->aspect_ratio;
    }
    return nat_ratio;
}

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

float compute_vertical_box_baseline_offset(const GravityLayoutTree* tree,
                                           GravityBoxId item_id,
                                           bool use_last,
                                           bool from_right = false,
                                           bool is_orth = false,
                                           bool use_central_baseline = false,
                                           bool mixed_uses_central = true) noexcept {
    if (tree == nullptr || item_id == GRAVITY_BOX_INVALID || item_id >= tree->boxes.size()) {
        return 0.0F;
    }
    const BoxRecord& root = tree->boxes[item_id];
    const GravityComputedStyleExt* rex = box_ext(tree, item_id);
    const bool over_is_left = (rex != nullptr && rex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
    auto ret_x = [&](float abs_x) noexcept -> float {
        return from_right ? ((root.border_box.x + root.border_box.width) - abs_x)
                          : (abs_x - root.border_box.x);
    };
    if (root.line_clamp_has_baseline) {
        const float bl_off = use_last ? root.line_clamp_last_bl_offset : root.line_clamp_first_bl_offset;
        return ret_x(root.border_box.x + bl_off);
    }
    /* CSS Writing Modes L3 §4.2 / Align L3 §9.2: empty vertical boxes whose dominant
     * baseline is central synthesize their baseline at the geometric block center. */
    const bool root_central =
        use_central_baseline ||
        (mixed_uses_central && !is_orth && rex != nullptr &&
         is_vertical_writing_mode(rex->writing_mode) &&
         rex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
         rex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
         rex->writing_mode != GRAVITY_WM_SIDEWAYS_RL);
    const float syn_x = root_central
                            ? (root.border_box.x + root.border_box.width * kHalf)
                            : (over_is_left ? (root.border_box.x + root.border_box.width)
                                            : root.border_box.x);
    if (is_orth) {
        return ret_x(syn_x);
    }
    auto is_x_scroll_container = [&](const BoxRecord& bx, GravityBoxId id) noexcept -> bool {
        const GravityComputedStyleExt* ex = box_ext(tree, id);
        const GravityCssOverflow ox = (ex != nullptr && ex->overflow_x != GRAVITY_OVERFLOW_VISIBLE)
                                          ? ex->overflow_x
                                          : bx.style.overflow_x;
        return ox != GRAVITY_OVERFLOW_VISIBLE && ox != GRAVITY_OVERFLOW_CLIP;
    };
    static constexpr float kUnboundedBaselineLimit = 1e20F;
    struct Frame {
        GravityBoxId id = GRAVITY_BOX_INVALID;
        bool last_mode = false;
        bool is_ib_fallback = false;
        bool is_row_fallback = false;
        float clamp_min_abs = -kUnboundedBaselineLimit;
        float clamp_max_abs = kUnboundedBaselineLimit;
    };
    float init_min = -kUnboundedBaselineLimit;
    float init_max = kUnboundedBaselineLimit;
    if (is_x_scroll_container(root, item_id)) {
        init_min = root.border_box.x;
        init_max = root.border_box.x + root.border_box.width;
    }
    std::vector<Frame> stk{Frame{item_id, use_last, false, false, init_min, init_max}};
    const size_t max_visits = tree->boxes.size() * 2U;
    size_t visits = 0U;
    while (!stk.empty() && visits < max_visits) {
        const Frame cur = stk.back();
        stk.pop_back();
        ++visits;
        const BoxRecord& bcur = tree->boxes[cur.id];
        if (cur.is_row_fallback) {
            /* CSS Align 3 §9.2 / CSS2 §17.5.3: when a vertical table row has no baseline-aligned
             * cells, synthesize its baseline from its cells' content boxes (central midpoint in
             * vertical-rl/lr mixed/upright, or under-edge in sideways). */
            bool any_cell = false;
            float min_cx0 = kUnboundedBaselineLimit;
            float max_cx1 = -kUnboundedBaselineLimit;
            for (GravityBoxId ch = bcur.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cell = tree->boxes[ch];
                if (is_out_of_flow(cell)) continue;
                any_cell = true;
                min_cx0 = std::min(min_cx0, cell.content_box.x);
                max_cx1 = std::max(max_cx1, cell.content_box.x + cell.content_box.width);
            }
            if (any_cell) {
                const float row_abs_x = root_central
                                            ? ((min_cx0 + max_cx1) * kHalf)
                                            : (over_is_left ? max_cx1 : min_cx0);
                return ret_x(std::clamp(row_abs_x, cur.clamp_min_abs, cur.clamp_max_abs));
            }
            continue;
        }
        const float eff_min = is_x_scroll_container(bcur, cur.id)
                                  ? std::max(cur.clamp_min_abs, bcur.border_box.x)
                                  : cur.clamp_min_abs;
        const float eff_max = is_x_scroll_container(bcur, cur.id)
                                  ? std::min(cur.clamp_max_abs, bcur.border_box.x + bcur.border_box.width)
                                  : cur.clamp_max_abs;
        if (cur.is_ib_fallback) {
            const GravityComputedStyleExt* ibx = box_ext(tree, cur.id);
            const bool ib_central =
                use_central_baseline ||
                (ibx != nullptr && is_vertical_writing_mode(ibx->writing_mode) &&
                 ibx->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                 ibx->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                 ibx->writing_mode != GRAVITY_WM_SIDEWAYS_RL);
            const bool ib_over_left = (ibx != nullptr && ibx->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
            const float ib_x = ib_central
                                   ? (bcur.border_box.x + bcur.border_box.width * kHalf)
                                   : (ib_over_left ? (bcur.border_box.x + bcur.border_box.width) : bcur.border_box.x);
            return ret_x(std::clamp(ib_x, eff_min, eff_max));
        }
        {
            float mc_abs_x = 0.0F;
            if (resolve_multicol_baseline_offset(tree, cur.id, cur.last_mode, true, from_right,
                                                 mixed_uses_central, mc_abs_x)) {
                return ret_x(std::clamp(mc_abs_x, eff_min, eff_max));
            }
        }
        if (bcur.kind == GRAVITY_BOX_TEXT && !bcur.text.empty() && bcur.border_box.width > 0.0F) {
            const GravityComputedStyleExt* bex = box_ext(tree, cur.id);
            const float line_w = std::min(
                bcur.border_box.width,
                std::max(bcur.style.font_size_px, bcur.style.line_height_px));
            const bool rl_blk = (bex != nullptr && is_vertical_rl_order(bex->writing_mode));
            const bool pick_right = (rl_blk != cur.last_mode);
            const float line_x = pick_right
                                     ? (bcur.border_box.x + bcur.border_box.width - line_w)
                                     : bcur.border_box.x;
            const bool use_alphabetic =
                (bex != nullptr &&
                 (bex->text_orientation == GRAVITY_TEXT_ORIENT_SIDEWAYS ||
                  bex->writing_mode == GRAVITY_WM_SIDEWAYS_LR ||
                  bex->writing_mode == GRAVITY_WM_SIDEWAYS_RL ||
                  (!mixed_uses_central && bex->text_orientation != GRAVITY_TEXT_ORIENT_UPRIGHT)));
            float base_x = line_x + line_w * kHalf;
            if (use_alphabetic) {
                const float half_lead = (line_w - bcur.style.font_size_px) * kHalf;
                const float raw_asc = bcur.style.font_size_px *
                                      (static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                                       static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN));
                const float asc = half_lead + std::round(raw_asc);
                const bool asc_left =
                    (bex != nullptr && bex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                base_x = asc_left ? (line_x + asc) : (line_x + line_w - asc);
            }
            return ret_x(std::clamp(base_x, eff_min, eff_max));
        }
        if (cur.id != item_id && bcur.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
            gravity_dom_node_local_name(tree->document, bcur.dom_node) == GRAVITY_ATOM_BR) {
            /* CSS 2.2 §10.8.1 / CSS Inline L3: a leading <br> establishes an empty
             * first vertical line box whose baseline contributes to first-baseline alignment. */
            if (!cur.last_mode && bcur.parent != GRAVITY_BOX_INVALID &&
                bcur.parent < tree->boxes.size() && tree->boxes[bcur.parent].first_child == cur.id) {
                const BoxRecord& pb = tree->boxes[bcur.parent];
                const GravityComputedStyleExt* bx = box_ext(tree, cur.id);
                const float br_lw = std::max(bcur.style.font_size_px, bcur.style.line_height_px);
                const bool rl_blk = (bx != nullptr && is_vertical_rl_order(bx->writing_mode));
                const float line_x = rl_blk ? (pb.content_box.x + pb.content_box.width - br_lw)
                                            : pb.content_box.x;
                const bool use_alphabetic =
                    (bx != nullptr &&
                     (bx->text_orientation == GRAVITY_TEXT_ORIENT_SIDEWAYS ||
                      bx->writing_mode == GRAVITY_WM_SIDEWAYS_LR ||
                      bx->writing_mode == GRAVITY_WM_SIDEWAYS_RL ||
                      (!mixed_uses_central && bx->text_orientation != GRAVITY_TEXT_ORIENT_UPRIGHT)));
                float base_x = line_x + br_lw * kHalf;
                if (use_alphabetic) {
                    const float half_lead = (br_lw - bcur.style.font_size_px) * kHalf;
                    const float raw_asc = bcur.style.font_size_px *
                                          (static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                                           static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN));
                    const float asc = half_lead + std::round(raw_asc);
                    const bool asc_left =
                        (bx != nullptr && bx->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                    base_x = asc_left ? (line_x + asc) : (line_x + br_lw - asc);
                }
                return ret_x(std::clamp(base_x, eff_min, eff_max));
            }
            continue;
        }
        if (bcur.kind == GRAVITY_BOX_INLINE_BLOCK && cur.id != item_id) {
            const bool is_br_el = (bcur.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                                   gravity_dom_node_local_name(tree->document, bcur.dom_node) == GRAVITY_ATOM_BR);
            if (!is_br_el) {
                const GravityComputedStyleExt* ibx = box_ext(tree, cur.id);
                const uint8_t valign = (ibx != nullptr) ? ibx->vertical_align : 0U;
                const BoxRecord* par_b =
                    (bcur.parent != GRAVITY_BOX_INVALID && bcur.parent < tree->boxes.size())
                        ? &tree->boxes[bcur.parent]
                        : nullptr;
                if (valign == 2U && par_b != nullptr && par_b->style.font_size_px > kEps) {
                    const GravityComputedStyleExt* par_ex = box_ext(tree, bcur.parent);
                    const bool over_left =
                        (par_ex != nullptr && par_ex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                    const float half_x =
                        par_b->style.font_size_px *
                        (static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                         static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN)) *
                        kHalf;
                    const float mid_x = bcur.border_box.x + bcur.border_box.width * kHalf;
                    const float abs_x = over_left ? (mid_x + half_x) : (mid_x - half_x);
                    return ret_x(std::clamp(abs_x, eff_min, eff_max));
                }
                if ((valign == 1U || valign == 3U || valign == 4U || valign == 5U) &&
                    par_b != nullptr && par_b->style.font_size_px <= kEps &&
                    bcur.first_child == GRAVITY_BOX_INVALID) {
                    const GravityComputedStyleExt* par_ex = box_ext(tree, bcur.parent);
                    const bool over_left =
                        (par_ex != nullptr && par_ex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                    const bool to_over = (valign == 1U || valign == 4U);
                    const bool pick_left = (over_left == to_over);
                    const float abs_x = pick_left
                                            ? (bcur.border_box.x - bcur.margin.left)
                                            : (bcur.border_box.x + bcur.border_box.width + bcur.margin.right);
                    return ret_x(std::clamp(abs_x, eff_min, eff_max));
                }
                stk.push_back(Frame{cur.id, true, true, false, eff_min, eff_max});
            }
        }
        std::vector<GravityBoxId> chs;
        bool child_last = cur.last_mode;
        select_container_baseline_children(tree, bcur, true, cur.last_mode, chs, child_last);
        if (cur.id != item_id && bcur.kind == GRAVITY_BOX_TABLE_ROW) {
            stk.push_back(Frame{cur.id, cur.last_mode, false, true, eff_min, eff_max});
        }
        if (child_last) {
            for (GravityBoxId c : chs) stk.push_back(Frame{c, true, false, false, eff_min, eff_max});
        } else {
            for (size_t i = chs.size(); i > 0U; --i) {
                stk.push_back(Frame{chs[i - 1U], false, false, false, eff_min, eff_max});
            }
        }
    }
    if (root.kind == GRAVITY_BOX_INLINE_BLOCK && !use_central_baseline) {
        const bool is_mixed_orient = (rex == nullptr || rex->text_orientation == GRAVITY_TEXT_ORIENT_MIXED);
        const float ib_syn_x = is_mixed_orient
                                   ? (root.border_box.x + root.border_box.width * kHalf)
                                   : syn_x;
        return ret_x(std::clamp(ib_syn_x, init_min, init_max));
    }
    return ret_x(std::clamp(syn_x, init_min, init_max));
}

bool is_stretchable_form_control(const GravityDocument* doc,
                                 GravityNodeId node,
                                 const GravityComputedStyleExt* ex = nullptr,
                                 const BoxRecord* bx = nullptr,
                                 bool check_block = false) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    if (gravity_dom_node_local_name(doc, node) != GRAVITY_ATOM_INPUT) return false;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom ta = gravity_atom_lookup(atoms, kAttrType.data(), kAttrType.size());
    bool is_range = false;
    bool is_text_like = true;
    if (ta != GRAVITY_ATOM_INVALID) {
        GravityStrSpan val{};
        if (gravity_dom_element_get_attr(doc, node, ta, &val) && val.data != nullptr) {
            const std::string_view tv(val.data, val.length);
            is_range = ascii_iequals(tv, kAttrValueRange);
            is_text_like = is_range || ascii_iequals(tv, "text") ||
                           ascii_iequals(tv, "search") || ascii_iequals(tv, "email") ||
                           ascii_iequals(tv, "url") || ascii_iequals(tv, "tel") ||
                           ascii_iequals(tv, "password") || ascii_iequals(tv, "number");
        }
    }
    if (is_range) return true;
    if (!is_text_like || ex == nullptr || bx == nullptr) return false;
    const bool has_min = check_block ? ex->has_explicit_min_height : ex->has_explicit_min_width;
    const GravityCssLength mn = check_block ? bx->style.min_height : bx->style.min_width;
    return has_min && mn.unit == GRAVITY_LEN_PX && mn.value <= kEps;
}

bool is_compressible_input_control(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    if (gravity_dom_node_local_name(doc, node) != GRAVITY_ATOM_INPUT) return false;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom ta = gravity_atom_lookup(atoms, kAttrType.data(), kAttrType.size());
    if (ta == GRAVITY_ATOM_INVALID) return true;
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, ta, &val) || val.data == nullptr) return true;
    const std::string_view tv(val.data, val.length);
    return !ascii_iequals(tv, "button") && !ascii_iequals(tv, "submit") &&
           !ascii_iequals(tv, "reset");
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
        auto has_pct_dim = [](GravityCssLength l) noexcept -> bool {
            return l.unit == GRAVITY_LEN_PERCENT ||
                   (l.unit == GRAVITY_LEN_CALC && std::fabs(l.percent) > kEps);
        };
        if (bid != root || has_pct_dim(br.style.min_height) || has_pct_dim(br.style.max_height) ||
            has_pct_dim(br.style.height)) {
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
    float measured_col_auto_h = 0.0F;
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

void compute_just_offsets_d(GravityCssAlign align,
                            bool is_safe,
                            double free_space,
                            size_t count,
                            double gap,
                            double& out_initial_offset,
                            double& out_step_gap) noexcept {
    out_initial_offset = 0.0;
    out_step_gap = gap;
    if (count == 0U || std::fabs(free_space) <= 0.0) return;
    if (free_space < 0.0) {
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
            out_initial_offset = free_space * static_cast<double>(kHalf);
        }
        return;
    }
    switch (align) {
        case GRAVITY_ALIGN_FLEX_END:
            out_initial_offset = free_space;
            break;
        case GRAVITY_ALIGN_CENTER:
            out_initial_offset = free_space * static_cast<double>(kHalf);
            break;
        case GRAVITY_ALIGN_SPACE_BETWEEN:
            if (count > 1U) {
                out_step_gap = gap + free_space / static_cast<double>(count - 1U);
            }
            break;
        case GRAVITY_ALIGN_SPACE_AROUND: {
            const double unit = free_space / static_cast<double>(count);
            out_initial_offset = unit * static_cast<double>(kHalf);
            out_step_gap = gap + unit;
            break;
        }
        case GRAVITY_ALIGN_SPACE_EVENLY: {
            const double unit = free_space / static_cast<double>(count + 1U);
            out_initial_offset = unit;
            out_step_gap = gap + unit;
            break;
        }
        default:
            break;
    }
}

void compute_just_offsets(GravityCssAlign align,
                          bool is_safe,
                          float free_space,
                          size_t count,
                          float gap,
                          float& out_initial_offset,
                          float& out_step_gap) noexcept {
    double off_d = 0.0;
    double step_d = static_cast<double>(gap);
    compute_just_offsets_d(align, is_safe, static_cast<double>(free_space), count,
                           static_cast<double>(gap), off_d, step_d);
    out_initial_offset = static_cast<float>(off_d);
    out_step_gap = static_cast<float>(step_d);
}

void resolve_flex_line_lengths(std::vector<FlexItem>& items,
                               size_t start,
                               size_t count,
                               float avail_main,
                               bool has_definite_main) noexcept {
    double initial_used = 0.0;
    for (size_t i = 0U; i < count; ++i) {
        FlexItem& it = items[start + i];
        const float eff_max = std::max(it.min_main, it.max_main);
        it.target_main = std::clamp(it.base_main, it.min_main, eff_max);
        it.frozen = false;
        initial_used += static_cast<double>(it.target_main) + static_cast<double>(it.outer_main_chrome);
    }
    if (!has_definite_main) {
        /* Indefinite main container (e.g. column flex height: auto): freeze at clamped base_main */
        return;
    }

    const double avail_d = static_cast<double>(avail_main);
    const bool growing = (avail_d >= initial_used);
    /* CSS Flexbox §9.7 Step 2: size inflexible items at their hypothetical main size first. */
    double initial_free_space = avail_d;
    for (size_t i = 0U; i < count; ++i) {
        FlexItem& it = items[start + i];
        const float flex_factor = growing ? it.grow : it.shrink;
        const bool inflexible =
            (flex_factor <= 0.0F) ||
            (growing && it.base_main > it.target_main + kEps) ||
            (!growing && it.base_main < it.target_main - kEps);
        initial_free_space -= static_cast<double>(it.outer_main_chrome);
        if (inflexible) {
            it.frozen = true;
            initial_free_space -= static_cast<double>(it.target_main);
        } else {
            initial_free_space -= static_cast<double>(it.base_main);
        }
    }
    for (size_t iter = 0U; iter <= count; ++iter) {
        double free_space = avail_d;
        double weight_sum = 0.0;
        double factor_sum = 0.0;
        size_t unfrozen_count = 0U;
        size_t last_unfrozen = count;
        for (size_t i = 0U; i < count; ++i) {
            FlexItem& it = items[start + i];
            free_space -= static_cast<double>(it.outer_main_chrome);
            if (it.frozen) {
                free_space -= static_cast<double>(it.target_main);
            } else {
                free_space -= static_cast<double>(it.base_main);
                factor_sum += growing ? static_cast<double>(it.grow) : static_cast<double>(it.shrink);
                weight_sum += growing ? static_cast<double>(it.grow)
                                      : (static_cast<double>(it.shrink) *
                                         static_cast<double>(std::max(1.0F, it.base_main)));
                ++unfrozen_count;
                last_unfrozen = i;
            }
        }
        if (unfrozen_count == 0U) break;
        if (factor_sum < 1.0) {
            const double scaled_cap = initial_free_space * factor_sum;
            if (growing && free_space > scaled_cap) free_space = scaled_cap;
            else if (!growing && free_space < scaled_cap) free_space = scaled_cap;
        }

        if ((growing && free_space > static_cast<double>(kEps) && weight_sum > static_cast<double>(kEps)) ||
            (!growing && free_space < -static_cast<double>(kEps) && weight_sum > static_cast<double>(kEps))) {
            double accum_delta = 0.0;
            for (size_t i = 0U; i < count; ++i) {
                FlexItem& it = items[start + i];
                if (it.frozen) continue;
                double delta = 0.0;
                if (i == last_unfrozen) {
                    delta = free_space - accum_delta;
                } else {
                    const double ratio =
                        growing ? (static_cast<double>(it.grow) / weight_sum)
                                : ((static_cast<double>(it.shrink) *
                                    static_cast<double>(std::max(1.0F, it.base_main))) /
                                   weight_sum);
                    delta = free_space * ratio;
                }
                const float next_m = static_cast<float>(static_cast<double>(it.base_main) + delta);
                accum_delta += static_cast<double>(next_m) - static_cast<double>(it.base_main);
                it.target_main = next_m;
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
    bool has_explicit_col = false;
    bool has_explicit_row = false;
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
    size_t col_auto_repeat_start = 0U;
    size_t col_auto_repeat_end = 0U;
    bool row_auto_fill = false;
    bool row_auto_fit = false;
    size_t row_auto_repeat_start = 0U;
    size_t row_auto_repeat_end = 0U;
    bool subgrid_cols_active = false;
    bool subgrid_rows_active = false;
    bool has_subgrid_col_offsets = false;
    bool has_subgrid_row_offsets = false;
    std::vector<float> subgrid_col_offsets;
    std::vector<float> subgrid_row_offsets;
    float col_gap = 0.0F;
    float row_gap = 0.0F;
    std::vector<std::vector<std::string>> col_line_names;
    std::vector<std::vector<std::string>> row_line_names;
};

void resolve_grid_axis_line_placement(const GravityStyleTree* styles,
                                      GravityNodeId item_node,
                                      bool is_col,
                                      size_t exp_tracks,
                                      const std::vector<std::vector<std::string>>& lnames,
                                      int32_t in_s,
                                      int32_t in_e,
                                      bool in_span,
                                      int32_t& out_s,
                                      int32_t& out_e,
                                      bool& out_span,
                                      bool* out_s_is_abs = nullptr,
                                      bool* out_e_is_abs = nullptr) {
    out_s = in_s;
    out_e = in_e;
    out_span = in_span;
    if (out_s_is_abs != nullptr) *out_s_is_abs = false;
    if (out_e_is_abs != nullptr) *out_e_is_abs = false;
    GravityCssGridPlacementToken ps{};
    GravityCssGridPlacementToken pe{};
    const bool has_ps = gravity_css_grid_placement_spec(styles, item_node, is_col, false, &ps);
    const bool has_pe = gravity_css_grid_placement_spec(styles, item_node, is_col, true, &pe);
    if (!has_ps && !has_pe) return;

    auto find_nth_line_exact = [&](std::string_view name, int32_t nth, bool* out_found) noexcept -> int32_t {
        if (out_found != nullptr) *out_found = false;
        if (nth == 0) nth = 1;
        const size_t b_cnt = lnames.size();
        if (nth > 0) {
            int32_t seen = 0;
            for (size_t i = 0U; i < b_cnt; ++i) {
                for (const std::string& cand : lnames[i]) {
                    if (cand == name) {
                        ++seen;
                        if (seen == nth) {
                            if (out_found != nullptr) *out_found = true;
                            return static_cast<int32_t>(i) + 1;
                        }
                        break;
                    }
                }
            }
            return static_cast<int32_t>(exp_tracks + 1U) + (nth - seen);
        }
        const int32_t want = -nth;
        int32_t seen = 0;
        for (size_t i = b_cnt; i > 0U; --i) {
            const size_t idx = i - 1U;
            for (const std::string& cand : lnames[idx]) {
                if (cand == name) {
                    ++seen;
                    if (seen == want) {
                        if (out_found != nullptr) *out_found = true;
                        return static_cast<int32_t>(idx) + 1;
                    }
                    break;
                }
            }
        }
        return 1 - (want - seen);
    };
    auto find_nth_line = [&](std::string_view name, int32_t nth, bool is_end_side) -> int32_t {
        bool found_area = false;
        const std::string area_nm = std::string(name) + (is_end_side ? "-end" : "-start");
        const int32_t area_line = find_nth_line_exact(area_nm, nth, &found_area);
        if (found_area) return area_line;
        return find_nth_line_exact(name, nth, nullptr);
    };
    const int32_t norm_line_end = static_cast<int32_t>(exp_tracks) + 1;
    auto norm_abs_line = [&](int32_t l) noexcept -> int32_t {
        return (l < 0) ? (norm_line_end + l + 1) : l;
    };
    auto find_span_to_name = [&](int32_t s_norm, std::string_view name, int32_t count) noexcept -> int32_t {
        const int32_t want = std::max(1, count);
        int32_t seen = 0;
        const size_t start_search = (s_norm > 0) ? static_cast<size_t>(s_norm) : 0U;
        for (size_t i = start_search; i < lnames.size(); ++i) {
            for (const std::string& cand : lnames[i]) {
                if (cand == name) {
                    ++seen;
                    if (seen == want) return static_cast<int32_t>(i) + 1;
                    break;
                }
            }
        }
        const int32_t fallback = std::max(s_norm, static_cast<int32_t>(exp_tracks + 1U)) + (want - seen);
        return std::max(s_norm + 1, fallback);
    };
    auto find_span_to_name_back = [&](int32_t e_norm, std::string_view name, int32_t count) noexcept -> int32_t {
        const int32_t want = std::max(1, count);
        int32_t seen = 0;
        const size_t lim = (e_norm > 1) ? std::min<size_t>(static_cast<size_t>(e_norm - 1), lnames.size()) : 0U;
        for (size_t i = lim; i > 0U; --i) {
            const size_t idx = i - 1U;
            for (const std::string& cand : lnames[idx]) {
                if (cand == name) {
                    ++seen;
                    if (seen == want) return static_cast<int32_t>(idx) + 1;
                    break;
                }
            }
        }
        const int32_t rem = want - seen;
        return (e_norm <= 0) ? (e_norm - rem) : std::min(e_norm - 1, 1 - rem);
    };

    bool s_abs = (out_s_is_abs != nullptr && *out_s_is_abs);
    bool e_abs = (out_e_is_abs != nullptr && *out_e_is_abs);
    if (has_ps && !ps.is_span && ps.ident_len > 0U) {
        out_s = find_nth_line(std::string_view(ps.ident, ps.ident_len), ps.num, false);
        s_abs = true;
    }
    if (has_pe) {
        if (pe.is_span && pe.ident_len > 0U) {
            if (out_s != 0 || s_abs) {
                const int32_t s_norm = s_abs ? out_s : norm_abs_line(out_s);
                out_e = find_span_to_name(s_norm, std::string_view(pe.ident, pe.ident_len), pe.num);
                out_span = false;
                e_abs = true;
            } else {
                /* CSS Grid §9.2: a lone span targeting a named line resolves to span 1. */
                out_e = (pe.ident_len > 0U) ? -1 : -std::max(1, pe.num);
                out_span = true;
            }
        } else if (!pe.is_span && pe.ident_len > 0U) {
            out_e = find_nth_line(std::string_view(pe.ident, pe.ident_len), pe.num, true);
            out_span = false;
            e_abs = true;
        }
    }
    if (has_ps && ps.is_span) {
        if ((out_e != 0 || e_abs) && !out_span) {
            const int32_t e_norm = e_abs ? out_e : norm_abs_line(out_e);
            if (ps.ident_len > 0U) {
                out_s = find_span_to_name_back(e_norm, std::string_view(ps.ident, ps.ident_len), ps.num);
            } else {
                out_s = e_norm - std::max(1, ps.num);
            }
            out_e = e_norm;
            s_abs = true;
            e_abs = true;
        } else {
            /* CSS Grid §8.3: if end is auto or also a span, start span governs auto placement.
             * CSS Grid §9.2: a lone span targeting a named line resolves to span 1. */
            out_s = 0;
            out_e = (ps.ident_len > 0U) ? -1 : -std::max(1, ps.num);
            out_span = true;
            s_abs = false;
            e_abs = false;
        }
    }
    if (out_s_is_abs != nullptr) *out_s_is_abs = s_abs;
    if (out_e_is_abs != nullptr) *out_e_is_abs = e_abs;
}

bool is_fit_content_track(const GridTrackSpec& tr) noexcept {
    return !tr.is_minmax && tr.min_len.unit == GRAVITY_LEN_FIT_CONTENT &&
           tr.max_len.unit != GRAVITY_LEN_FIT_CONTENT;
}

GravityCssLength effective_min_len(const GridTrackSpec& tr) noexcept {
    if (is_fit_content_track(tr)) return GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    /* CSS Grid §7.2.4: bare <flex> (e.g. 0fr, 1fr) is shorthand for minmax(auto, <flex>). */
    if (!tr.is_minmax && tr.min_len.unit == GRAVITY_LEN_FR) {
        return GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    }
    return tr.min_len;
}

GravityCssLength effective_max_len(const GridTrackSpec& tr) noexcept {
    if (is_fit_content_track(tr)) return GravityCssLength{GRAVITY_LEN_MAX_CONTENT, 0.0F, 0.0F};
    return tr.is_minmax ? tr.max_len : tr.min_len;
}

bool is_fr_track(const GridTrackSpec& tr) noexcept {
    return effective_max_len(tr).unit == GRAVITY_LEN_FR;
}

float estimate_vertical_item_min_content_h(const GravityLayoutTree* tree,
                                           GravityBoxId item_box,
                                           const GravityLayoutOptions& opts) noexcept {
    if (tree == nullptr || item_box == GRAVITY_BOX_INVALID) return 0.0F;
    const BoxRecord& ib = tree->boxes[item_box];
    const GravityEdgeSizes ip = resolve_edges_px(ib.style.padding, 0.0F);
    const GravityEdgeSizes ibr = resolve_edges_px(ib.style.border_width, 0.0F);
    const GravityEdgeSizes im = resolve_edges_px(ib.style.margin, 0.0F);
    float max_w = 0.0F;
    std::vector<GravityBoxId> stk{item_box};
    auto is_ws = [](char ch) noexcept -> bool {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
    };
    while (!stk.empty()) {
        const GravityBoxId bid = stk.back();
        stk.pop_back();
        const BoxRecord& cb = tree->boxes[bid];
        if (cb.style.display == GRAVITY_DISPLAY_NONE) continue;
        if (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty()) {
            const GravityComputedStyleExt* tex = box_ext(tree, bid);
            const float tls = (tex != nullptr) ? tex->letter_spacing_px : 0.0F;
            const float tws = (tex != nullptr) ? tex->word_spacing_px : 0.0F;
            const bool tna = font_is_explicit_non_ahem(tex);
            const float wf_ch = (tex != nullptr) ? tex->loaded_font_ch_ratio : 0.0F;
            size_t ti = 0U;
            while (ti < cb.text.size()) {
                while (ti < cb.text.size() && is_ws(cb.text[ti])) ++ti;
                const size_t ws = ti;
                while (ti < cb.text.size() && !is_ws(cb.text[ti])) ++ti;
                if (ti > ws) {
                    max_w = std::max(
                        max_w, measure_text(opts, std::string_view(cb.text.data() + ws, ti - ws),
                                            cb.style.font_size_px, cb.style.font_weight,
                                            tls, tws, tna, wf_ch, tex).width_px);
                }
            }
        } else {
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                stk.push_back(ch);
            }
        }
    }
    if (max_w <= kEps) return 0.0F;
    return max_w + ip.top + ip.bottom + ibr.top + ibr.bottom + im.top + im.bottom;
}

float estimate_item_row_avail_height(const GridModel& model,
                                     size_t row_start,
                                     size_t row_span,
                                     float container_avail_h,
                                     bool has_def_cont_h,
                                     const GravityLayoutTree* tree = nullptr,
                                     GravityBoxId item_box = GRAVITY_BOX_INVALID,
                                     const GravityLayoutOptions* opts = nullptr,
                                     GravityCssAlign align_content = GRAVITY_ALIGN_STRETCH) noexcept {
    const size_t n_rows = model.rows.size();
    if (n_rows == 0U || row_span == 0U || row_start >= n_rows) return container_avail_h;
    bool all_span_min_content = (row_span >= 1U && row_start + row_span <= n_rows);
    for (size_t r = row_start; all_span_min_content && r < row_start + row_span; ++r) {
        if (effective_max_len(model.rows[r]).unit != GRAVITY_LEN_MIN_CONTENT) {
            all_span_min_content = false;
        }
    }
    if (all_span_min_content && tree != nullptr && item_box != GRAVITY_BOX_INVALID && opts != nullptr) {
        const float mc_h = estimate_vertical_item_min_content_h(tree, item_box, *opts);
        if (mc_h > kEps) return mc_h;
    }
    const size_t r_end = std::min(n_rows, row_start + row_span);
    const size_t span_gaps = (r_end > row_start + 1U) ? (r_end - row_start - 1U) : 0U;
    float sum_fixed_tracks_only = 0.0F;
    bool all_bounded = true;
    for (size_t r = row_start; r < r_end; ++r) {
        const GridTrackSpec& tr = model.rows[r];
        if (is_fit_content_track(tr) &&
            (tr.max_len.unit == GRAVITY_LEN_PX ||
             (has_def_cont_h &&
              (tr.max_len.unit == GRAVITY_LEN_PERCENT || tr.max_len.unit == GRAVITY_LEN_CALC)))) {
            sum_fixed_tracks_only += std::max(0.0F, resolve_length_px(tr.max_len, container_avail_h, 0.0F));
        } else {
            const GravityCssLength mx = effective_max_len(tr);
            if (mx.unit == GRAVITY_LEN_PX ||
                (has_def_cont_h && (mx.unit == GRAVITY_LEN_PERCENT || mx.unit == GRAVITY_LEN_CALC))) {
                sum_fixed_tracks_only += std::max(0.0F, resolve_length_px(mx, container_avail_h, 0.0F));
            } else {
                all_bounded = false;
                break;
            }
        }
    }
    const float sum_fixed = sum_fixed_tracks_only + model.row_gap * static_cast<float>(span_gaps);
    if (all_bounded && sum_fixed > 0.0F) {
        if (has_def_cont_h && container_avail_h > 0.0F) {
            if (span_gaps > 0U) {
                if (align_content == GRAVITY_ALIGN_SPACE_BETWEEN ||
                    align_content == GRAVITY_ALIGN_SPACE_AROUND ||
                    align_content == GRAVITY_ALIGN_SPACE_EVENLY) {
                    bool all_rows_def = true;
                    float total_all_rows = model.row_gap * static_cast<float>(n_rows > 1U ? (n_rows - 1U) : 0U);
                    for (size_t r = 0U; r < n_rows; ++r) {
                        const GravityCssLength rmx = effective_max_len(model.rows[r]);
                        if (rmx.unit == GRAVITY_LEN_PX ||
                            rmx.unit == GRAVITY_LEN_PERCENT ||
                            rmx.unit == GRAVITY_LEN_CALC) {
                            total_all_rows += std::max(0.0F, resolve_length_px(rmx, container_avail_h, 0.0F));
                        } else {
                            all_rows_def = false;
                            break;
                        }
                    }
                    if (all_rows_def && container_avail_h > total_all_rows + kEps) {
                        float ac_start = 0.0F;
                        float ac_step = model.row_gap;
                        compute_just_offsets(align_content, false, container_avail_h - total_all_rows,
                                             n_rows, model.row_gap, ac_start, ac_step);
                        return std::min(container_avail_h,
                                        sum_fixed_tracks_only + ac_step * static_cast<float>(span_gaps));
                    }
                }
                return 0.0F;
            }
            /* Fixed minmax max-bounds still clamp against the container only when tighter
             * than remaining definite height (e.g. minmax(auto, 100px) in 150px grid). */
            return std::min(sum_fixed, container_avail_h);
        }
        return (span_gaps > 0U) ? 0.0F : sum_fixed;
    }
    if (has_def_cont_h && container_avail_h > 0.0F) {
        bool all_auto_or_def = true;
        for (size_t r = 0U; r < n_rows; ++r) {
            const GridTrackSpec& tr = model.rows[r];
            if (is_fit_content_track(tr) ||
                effective_min_len(tr).unit == GRAVITY_LEN_MIN_CONTENT ||
                effective_min_len(tr).unit == GRAVITY_LEN_MAX_CONTENT) {
                all_auto_or_def = false;
                break;
            }
        }
        if (row_span > 1U && n_rows > 1U) {
            return 0.0F;
        }
        if (!all_auto_or_def && n_rows > 1U) {
            return 0.0F;
        }
        const float gaps_total = model.row_gap * static_cast<float>(n_rows > 1U ? n_rows - 1U : 0U);
        const float per_row = std::max(0.0F, (container_avail_h - gaps_total) / static_cast<float>(n_rows));
        return per_row * static_cast<float>(r_end - row_start) +
               model.row_gap * static_cast<float>(r_end > row_start + 1U ? (r_end - row_start - 1U) : 0U);
    }
    return 0.0F;
}

float estimate_orthogonal_vert_item_width(const GravityLayoutTree* tree,
                                          GravityBoxId item_box,
                                          float avail_h,
                                          const GravityLayoutOptions& opts) noexcept {
    if (tree == nullptr || item_box == GRAVITY_BOX_INVALID || avail_h <= kEps) return -1.0F;
    const BoxRecord& ib = tree->boxes[item_box];
    const GravityComputedStyleExt* iex = box_ext(tree, item_box);
    if (iex == nullptr || !is_vertical_writing_mode(iex->writing_mode)) return -1.0F;
    if (ib.style.width.unit != GRAVITY_LEN_AUTO && ib.style.width.unit != GRAVITY_LEN_NONE) return -1.0F;
    const GravityEdgeSizes ip = resolve_edges_px(ib.style.padding, 0.0F);
    const GravityEdgeSizes ibr = resolve_edges_px(ib.style.border_width, 0.0F);
    const GravityEdgeSizes im = resolve_edges_px(ib.style.margin, 0.0F);
    const float v_pbm = ip.top + ip.bottom + ibr.top + ibr.bottom + im.top + im.bottom;
    const float h_pb = ip.left + ip.right + ibr.left + ibr.right;
    const float budget_h = std::max(0.0F, avail_h - v_pbm);
    if (budget_h <= kEps) return -1.0F;

    size_t col_count = 0U;
    float cur_y = 0.0F;
    bool has_word_on_col = false;
    bool any_text = false;
    float max_col_lh = std::max(0.0F, ib.style.line_height_px);
    std::vector<GravityBoxId> stk;
    for (GravityBoxId ch = ib.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        stk.push_back(ch);
    }
    std::reverse(stk.begin(), stk.end());
    auto is_ws = [](char ch) noexcept -> bool {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
    };
    while (!stk.empty()) {
        const GravityBoxId bid = stk.back();
        stk.pop_back();
        const BoxRecord& cb = tree->boxes[bid];
        if (cb.style.display == GRAVITY_DISPLAY_NONE) continue;
        if (tree->document != nullptr && cb.dom_node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR) {
            if (!has_word_on_col) ++col_count;
            cur_y = 0.0F;
            has_word_on_col = false;
            any_text = true;
            continue;
        }
        if (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty()) {
            const GravityComputedStyleExt* tex = box_ext(tree, bid);
            const float tls = (tex != nullptr) ? tex->letter_spacing_px : 0.0F;
            const float tws = (tex != nullptr) ? tex->word_spacing_px : 0.0F;
            const bool tna = font_is_explicit_non_ahem(tex);
            const float wf_ch = (tex != nullptr) ? tex->loaded_font_ch_ratio : 0.0F;
            const float sp_w = measure_text(opts, " ", cb.style.font_size_px, cb.style.font_weight,
                                            tls, tws, tna, wf_ch, tex).width_px;
            max_col_lh = std::max(max_col_lh, std::max(0.0F, cb.style.line_height_px));
            size_t ti = 0U;
            while (ti < cb.text.size()) {
                while (ti < cb.text.size() && is_ws(cb.text[ti])) ++ti;
                const size_t ws = ti;
                while (ti < cb.text.size() && !is_ws(cb.text[ti])) ++ti;
                if (ti <= ws) continue;
                any_text = true;
                const float ww = measure_text(opts, std::string_view(cb.text.data() + ws, ti - ws),
                                              cb.style.font_size_px, cb.style.font_weight,
                                              tls, tws, tna, wf_ch, tex).width_px;
                if (!has_word_on_col) {
                    ++col_count;
                    cur_y = ww;
                    has_word_on_col = true;
                } else if (cur_y + sp_w + ww <= budget_h + kEps) {
                    cur_y += sp_w + ww;
                } else {
                    ++col_count;
                    cur_y = ww;
                }
            }
        } else if (cb.kind == GRAVITY_BOX_INLINE) {
            std::vector<GravityBoxId> chs;
            for (GravityBoxId c2 = cb.first_child; c2 != GRAVITY_BOX_INVALID; c2 = tree->boxes[c2].next_sibling) {
                chs.push_back(c2);
            }
            for (size_t i = chs.size(); i > 0U; --i) stk.push_back(chs[i - 1U]);
        }
    }
    if (!any_text || col_count == 0U || max_col_lh <= kEps) return -1.0F;
    return static_cast<float>(col_count) * max_col_lh + h_pb;
}

bool is_pct_len(GravityCssLength l) noexcept {
    return l.unit == GRAVITY_LEN_PERCENT ||
           (l.unit == GRAVITY_LEN_CALC && std::fabs(l.percent) > kEps);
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

float resolve_parent_definite_height_px(const GravityLayoutTree* tree, const BoxRecord& cbox) noexcept {
    if (tree == nullptr || cbox.parent == GRAVITY_BOX_INVALID || cbox.parent >= tree->boxes.size()) {
        return 0.0F;
    }
    const BoxRecord& pb = tree->boxes[cbox.parent];
    if (pb.style.height.unit == GRAVITY_LEN_PX && pb.style.height.value > 0.0F) {
        const float p_vchr =
            (pb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                ? (pb.padding.top + pb.padding.bottom + pb.border.top + pb.border.bottom)
                : 0.0F;
        return std::max(0.0F, pb.style.height.value - p_vchr);
    }
    if (pb.style.height.unit != GRAVITY_LEN_AUTO && pb.style.height.unit != GRAVITY_LEN_NONE &&
        pb.content_box.height > 0.0F) {
        return pb.content_box.height;
    }
    return 0.0F;
}

bool is_resolvable_grid_bound_len(const GravityCssLength& l, float pct_basis_px) noexcept {
    if (l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_EM || l.unit == GRAVITY_LEN_REM ||
        l.unit == GRAVITY_LEN_VW || l.unit == GRAVITY_LEN_VH) {
        return true;
    }
    if (l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC) {
        return (std::fabs(l.percent) <= kEps) || (pct_basis_px > 0.0F);
    }
    return false;
}

void build_grid_model(GravityLayoutTree* tree,
                      const GravityStyleTree* styles,
                      GravityBoxId container,
                      float avail_width,
                      float avail_height,
                      const GravityLayoutOptions& opts,
                      bool collect_oof,
                      GridModel& out_model,
                      float indef_min_height = 0.0F) {
    const BoxRecord& cbox = tree->boxes[container];
    const GravityComputedStyleExt* cex = box_ext(tree, container);
    const bool vert_wm = (cex != nullptr && is_vertical_writing_mode(cex->writing_mode));
    const float col_avail = vert_wm ? (avail_height > 0.0F ? avail_height : indef_min_height) : avail_width;
    const float row_avail = vert_wm ? avail_width : (avail_height > 0.0F ? avail_height : indef_min_height);
    out_model.col_gap = resolve_box_prop_px(tree, container, "column-gap", cbox.style.column_gap, col_avail, 0.0F);
    out_model.row_gap = resolve_box_prop_px(tree, container, "row-gap", cbox.style.row_gap, row_avail, 0.0F);

    auto estimate_masonry_intr_track_px = [&](bool axis_is_col, GravityCssLengthUnit unit,
                                              float axis_avail,
                                              bool* out_has_subgrid = nullptr) -> float {
        if (out_has_subgrid != nullptr) *out_has_subgrid = false;
        float best = 0.0F;
        std::vector<GravityBoxId> scan_q;
        for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            scan_q.push_back(ch);
        }
        for (size_t qi = 0U; qi < scan_q.size(); ++qi) {
            const GravityBoxId ch = scan_q[qi];
            const BoxRecord& cb = tree->boxes[ch];
            if (cb.style.display == GRAVITY_DISPLAY_NONE) continue;
            if (cb.style.display == GRAVITY_DISPLAY_CONTENTS) {
                for (GravityBoxId cc = cb.first_child; cc != GRAVITY_BOX_INVALID;
                     cc = tree->boxes[cc].next_sibling) {
                    scan_q.push_back(cc);
                }
                continue;
            }
            if (is_out_of_flow(cb)) continue;
            const GravityComputedStyleExt* cb_ex = box_ext(tree, ch);
            const bool cb_is_subgrid_axis =
                (cb.kind == GRAVITY_BOX_GRID && cb_ex != nullptr &&
                 (axis_is_col ? cb_ex->grid_is_subgrid_cols : cb_ex->grid_is_subgrid_rows));
            if (cb_is_subgrid_axis) {
                if (out_has_subgrid != nullptr) *out_has_subgrid = true;
                for (GravityBoxId cc = cb.first_child; cc != GRAVITY_BOX_INVALID;
                     cc = tree->boxes[cc].next_sibling) {
                    scan_q.push_back(cc);
                }
                continue;
            }
            if (axis_is_col) {
                const IntrinsicSizes isz = compute_intrinsic_sizes(tree, ch, opts);
                const float v = (unit == GRAVITY_LEN_MIN_CONTENT) ? isz.min_content_width
                                                                  : isz.max_content_width;
                best = std::max(best, v);
            } else {
                const GravityEdgeSizes m = resolve_edges_px(cb.style.margin, col_avail);
                const GravityEdgeSizes pad = resolve_edges_px(cb.style.padding, col_avail);
                const GravityEdgeSizes brd = resolve_edges_px(cb.style.border_width, col_avail);
                const float v_chr = m.top + m.bottom + pad.top + pad.bottom +
                                    (cb.style.border_style[0] != GRAVITY_BORDER_NONE ? brd.top : 0.0F) +
                                    (cb.style.border_style[2] != GRAVITY_BORDER_NONE ? brd.bottom : 0.0F);
                if (cb.style.height.unit == GRAVITY_LEN_PX ||
                    cb.style.height.unit == GRAVITY_LEN_PERCENT ||
                    cb.style.height.unit == GRAVITY_LEN_CALC) {
                    const float h = resolve_box_prop_px(tree, ch, "height", cb.style.height, axis_avail, 0.0F);
                    const bool bb = (cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                    best = std::max(best, (bb ? h : (h + v_chr - m.top - m.bottom)) + m.top + m.bottom);
                } else {
                    const IntrinsicSizes isz = compute_intrinsic_sizes(tree, ch, opts);
                    best = std::max(best, isz.min_content_width > 0.0F ? v_chr : v_chr);
                }
            }
        }
        return best;
    };

    auto populate_axis_tracks = [&](const GravityCssGridTrack* explicit_ptr,
                                    size_t explicit_cnt,
                                    const GravityCssAutoRepeat& rep,
                                    float axis_avail,
                                    float axis_gap,
                                    bool axis_is_col,
                                    bool use_min_ceil,
                                    std::vector<GridTrackSpec>& out_tracks,
                                    bool& out_auto_fill,
                                    bool& out_auto_fit,
                                    size_t& out_rep_start,
                                    size_t& out_rep_end) {
        if (rep.mode == 0U || rep.count == 0U) {
            for (size_t i = 0U; i < explicit_cnt; ++i) {
                out_tracks.push_back(GridTrackSpec{explicit_ptr[i].min_size, explicit_ptr[i].max_size,
                                                   explicit_ptr[i].is_minmax});
            }
            return;
        }
        out_auto_fill = (rep.mode == 1U);
        out_auto_fit = (rep.mode == 2U);
        const size_t insert_at = std::min<size_t>(rep.insert_index, explicit_cnt);
        auto auto_repeat_track_floor = [&](const GravityCssGridTrack& tr) noexcept -> float {
            auto resolve_def = [&](GravityCssLength len, float& out_px) noexcept -> bool {
                if (len.unit == GRAVITY_LEN_PX || len.unit == GRAVITY_LEN_PERCENT ||
                    len.unit == GRAVITY_LEN_CALC) {
                    out_px = std::max(0.0F, resolve_length_px(len, axis_avail, 0.0F));
                    return true;
                }
                return false;
            };
            float min_px = 0.0F;
            const bool has_min = resolve_def(tr.min_size, min_px);
            float max_px = 0.0F;
            if (tr.is_minmax && resolve_def(tr.max_size, max_px)) {
                return has_min ? std::max(min_px, max_px) : max_px;
            }
            return has_min ? min_px : 0.0F;
        };
        float non_rep_px = axis_gap * static_cast<float>(explicit_cnt);
        for (size_t i = 0U; i < explicit_cnt; ++i) {
            non_rep_px += auto_repeat_track_floor(explicit_ptr[i]);
        }
        const size_t pat_cnt = std::min<size_t>(rep.count, static_cast<size_t>(GRAVITY_CSS_MAX_AUTO_REPEAT_TRACKS));
        float pat_min_sum = 0.0F;
        std::vector<float> pat_intr_px(pat_cnt, 0.0F);
        std::vector<bool> pat_has_sg(pat_cnt, false);
        for (size_t k = 0U; k < pat_cnt; ++k) {
            const GravityCssGridTrack& rt = rep.tracks[k];
            float tk_px = auto_repeat_track_floor(rt);
            if (tk_px <= 0.0F && cex != nullptr && cex->is_grid_lanes &&
                (rt.min_size.unit == GRAVITY_LEN_AUTO || rt.min_size.unit == GRAVITY_LEN_MIN_CONTENT ||
                 rt.min_size.unit == GRAVITY_LEN_MAX_CONTENT ||
                 rt.min_size.unit == GRAVITY_LEN_FIT_CONTENT)) {
                bool has_sg = false;
                tk_px = estimate_masonry_intr_track_px(axis_is_col, rt.min_size.unit, axis_avail, &has_sg);
                pat_intr_px[k] = tk_px;
                pat_has_sg[k] = has_sg;
            }
            pat_min_sum += std::max(0.0F, tk_px);
        }
        if (pat_min_sum < 1.0F) pat_min_sum = static_cast<float>(pat_cnt);
        const float rep_unit = pat_min_sum + static_cast<float>(pat_cnt) * axis_gap;
        const float rem_avail = std::max(0.0F, axis_avail - non_rep_px);
        const size_t max_reps = std::max<size_t>(
            1U, static_cast<size_t>(GRAVITY_CSS_MAX_INLINE_TRACKS) / std::max<size_t>(1U, pat_cnt));
        const size_t reps = std::clamp<size_t>(
            (rem_avail > 0.0F && rep_unit > kEps)
                ? static_cast<size_t>(use_min_ceil
                                          ? std::ceil((rem_avail + axis_gap) / rep_unit - kEps)
                                          : std::floor((rem_avail + axis_gap) / rep_unit))
                : 1U,
            1U, max_reps);

        for (size_t i = 0U; i < insert_at; ++i) {
            out_tracks.push_back(GridTrackSpec{explicit_ptr[i].min_size, explicit_ptr[i].max_size,
                                               explicit_ptr[i].is_minmax});
        }
        out_rep_start = out_tracks.size();
        for (size_t r = 0U; r < reps; ++r) {
            for (size_t k = 0U; k < pat_cnt; ++k) {
                const GravityCssGridTrack& rt = rep.tracks[k];
                if (cex != nullptr && cex->is_grid_lanes && rep.mode == 1U && pat_has_sg[k] &&
                    !rt.is_minmax && rt.min_size.unit == GRAVITY_LEN_AUTO && pat_intr_px[k] > 0.0F) {
                    const GravityCssLength fixed_l{GRAVITY_LEN_PX, pat_intr_px[k], 0.0F};
                    out_tracks.push_back(GridTrackSpec{fixed_l, rt.min_size, true});
                } else {
                    out_tracks.push_back(GridTrackSpec{rt.min_size, rt.max_size, rt.is_minmax});
                }
            }
        }
        out_rep_end = out_tracks.size();
        for (size_t i = insert_at; i < explicit_cnt; ++i) {
            out_tracks.push_back(GridTrackSpec{explicit_ptr[i].min_size, explicit_ptr[i].max_size,
                                               explicit_ptr[i].is_minmax});
        }
    };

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
        if (sg_ov->has_col_offsets && sg_ov->col_offsets.size() == sg_ov->col_widths.size()) {
            out_model.has_subgrid_col_offsets = true;
            out_model.subgrid_col_offsets = sg_ov->col_offsets;
        }
    } else if (cex != nullptr && cex->grid_is_subgrid_cols && sg_ov != nullptr &&
               sg_ov->auto_cols_from_span && sg_ov->span_col_count > 0U) {
        if (cbox.style.column_gap.unit == GRAVITY_LEN_NONE && sg_ov->has_col_gap) {
            out_model.col_gap = sg_ov->col_gap;
        }
        const GravityCssLength al{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        for (size_t c = 0U; c < sg_ov->span_col_count; ++c) {
            out_model.cols.push_back(GridTrackSpec{al, al, false});
        }
    } else if (cex != nullptr) {
        bool col_use_min_ceil = false;
        float rep_col_avail = col_avail;
        if (!vert_wm) {
            const bool c_def_w =
                (cbox.style.width.unit == GRAVITY_LEN_PX ||
                 cbox.style.width.unit == GRAVITY_LEN_PERCENT ||
                 cbox.style.width.unit == GRAVITY_LEN_CALC);
            const bool c_def_max_w =
                (cbox.style.max_width.unit == GRAVITY_LEN_PX ||
                 cbox.style.max_width.unit == GRAVITY_LEN_PERCENT ||
                 cbox.style.max_width.unit == GRAVITY_LEN_CALC);
            const bool c_def_min_w =
                cex->has_explicit_min_width &&
                (cbox.style.min_width.unit == GRAVITY_LEN_PX ||
                 cbox.style.min_width.unit == GRAVITY_LEN_PERCENT ||
                 cbox.style.min_width.unit == GRAVITY_LEN_CALC);
            if (!c_def_w && !c_def_max_w && c_def_min_w && !cbox.is_stretched_grid_item) {
                const bool shrink_w =
                    (is_inline_display(cbox.style.display) ||
                     cbox.style.float_mode != GRAVITY_FLOAT_NONE ||
                     cbox.style.position == GRAVITY_POSITION_ABSOLUTE ||
                     cbox.style.position == GRAVITY_POSITION_FIXED ||
                     cbox.style.width.unit == GRAVITY_LEN_MIN_CONTENT ||
                     cbox.style.width.unit == GRAVITY_LEN_MAX_CONTENT);
                if (shrink_w) {
                    const GravityEdgeSizes cp = resolve_edges_px(cbox.style.padding, col_avail);
                    const GravityEdgeSizes cbr = resolve_edges_px(cbox.style.border_width, col_avail);
                    const float c_chr = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                            ? (cp.left + cp.right + cbr.left + cbr.right)
                                            : 0.0F;
                    float par_w_b = 0.0F;
                    if (cbox.parent != GRAVITY_BOX_INVALID && cbox.parent < tree->boxes.size()) {
                        par_w_b = tree->boxes[cbox.parent].content_box.width;
                    }
                    const float min_w_avail = std::max(
                        0.0F, resolve_box_prop_px(tree, container, "min-width",
                                                  cbox.style.min_width, par_w_b, 0.0F) - c_chr);
                    if (min_w_avail >= col_avail - kEps) {
                        col_use_min_ceil = true;
                        rep_col_avail = min_w_avail;
                    }
                }
            }
        }
        populate_axis_tracks(tmpl_cols, tmpl_col_count, cex->grid_col_auto_repeat, rep_col_avail, out_model.col_gap,
                             true, col_use_min_ceil, out_model.cols, out_model.col_auto_fill, out_model.col_auto_fit,
                             out_model.col_auto_repeat_start, out_model.col_auto_repeat_end);
    } else {
        for (size_t c = 0U; c < tmpl_col_count; ++c) {
            out_model.cols.push_back(GridTrackSpec{tmpl_cols[c].min_size, tmpl_cols[c].max_size, tmpl_cols[c].is_minmax});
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
        if (sg_ov->has_row_offsets && sg_ov->row_offsets.size() == sg_ov->row_heights.size()) {
            out_model.has_subgrid_row_offsets = true;
            out_model.subgrid_row_offsets = sg_ov->row_offsets;
        }
    } else if (cex != nullptr && cex->grid_is_subgrid_rows && sg_ov != nullptr &&
               sg_ov->auto_rows_from_span && sg_ov->span_row_count > 0U) {
        if (cbox.style.row_gap.unit == GRAVITY_LEN_NONE && sg_ov->has_row_gap) {
            out_model.row_gap = sg_ov->row_gap;
        }
        const GravityCssLength al{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        for (size_t r = 0U; r < sg_ov->span_row_count; ++r) {
            out_model.rows.push_back(GridTrackSpec{al, al, false});
        }
    } else {
        if (cex != nullptr && cex->grid_is_subgrid_rows && sg_ov != nullptr && sg_ov->has_row_gap &&
            cbox.style.row_gap.unit == GRAVITY_LEN_NONE) {
            out_model.row_gap = sg_ov->row_gap;
        }
        if (cex != nullptr) {
            float rep_row_avail = row_avail;
            bool row_use_min_ceil = false;
            if (!vert_wm && avail_height <= 0.0F) {
                const GravityEdgeSizes rp =
                    (collect_oof && (cbox.padding.top > 0.0F || cbox.padding.bottom > 0.0F ||
                                     cbox.padding.left > 0.0F || cbox.padding.right > 0.0F))
                        ? cbox.padding
                        : resolve_edges_px(cbox.style.padding, col_avail);
                const GravityEdgeSizes rbr =
                    (collect_oof && (cbox.border.top > 0.0F || cbox.border.bottom > 0.0F ||
                                     cbox.border.left > 0.0F || cbox.border.right > 0.0F))
                        ? cbox.border
                        : resolve_edges_px(cbox.style.border_width, col_avail);
                const float r_chr = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                        ? (rp.top + rp.bottom + rbr.top + rbr.bottom)
                                        : 0.0F;
                const float pct_p_h = resolve_parent_definite_height_px(tree, cbox);
                const bool has_mx_r = is_resolvable_grid_bound_len(cbox.style.max_height, pct_p_h);
                const bool has_mn_r =
                    cex->has_explicit_min_height &&
                    is_resolvable_grid_bound_len(cbox.style.min_height, pct_p_h);
                float mx_r = 0.0F;
                if (has_mx_r) {
                    mx_r = std::max(
                        0.0F, resolve_box_prop_px(tree, container, "max-height", cbox.style.max_height,
                                                  pct_p_h, 0.0F) - r_chr);
                }
                float mn_r = 0.0F;
                if (has_mn_r) {
                    mn_r = std::max(
                        0.0F, resolve_box_prop_px(tree, container, "min-height", cbox.style.min_height,
                                                  pct_p_h, 0.0F) - r_chr);
                }
                rep_row_avail = std::max(mx_r, mn_r);
                row_use_min_ceil = (!has_mx_r && has_mn_r);
            }
            populate_axis_tracks(tmpl_rows, tmpl_row_count, cex->grid_row_auto_repeat, rep_row_avail, out_model.row_gap,
                                 false, row_use_min_ceil, out_model.rows, out_model.row_auto_fill, out_model.row_auto_fit,
                                 out_model.row_auto_repeat_start, out_model.row_auto_repeat_end);
        } else {
            for (size_t r = 0U; r < tmpl_row_count; ++r) {
                out_model.rows.push_back(GridTrackSpec{tmpl_rows[r].min_size, tmpl_rows[r].max_size, tmpl_rows[r].is_minmax});
            }
        }
    }

    size_t area_cols = 0U;
    size_t area_rows = 0U;
    gravity_css_grid_area_dimensions(styles, cbox.dom_node, &area_cols, &area_rows);
    if (!(cex != nullptr && cex->grid_is_subgrid_cols) && area_cols > out_model.cols.size()) {
        while (out_model.cols.size() < area_cols) {
            if (auto_col_count > 0U) {
                const GravityCssGridTrack& ac =
                    auto_cols[(out_model.cols.size() - tmpl_col_count) % auto_col_count];
                out_model.cols.push_back(GridTrackSpec{ac.min_size, ac.max_size, ac.is_minmax});
            } else {
                const GravityCssLength auto_col{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                out_model.cols.push_back(GridTrackSpec{auto_col, auto_col, false});
            }
        }
    }
    if (!(cex != nullptr && cex->grid_is_subgrid_rows) && area_rows > out_model.rows.size()) {
        while (out_model.rows.size() < area_rows) {
            if (auto_row_count > 0U) {
                const GravityCssGridTrack& ar =
                    auto_rows[(out_model.rows.size() - tmpl_row_count) % auto_row_count];
                out_model.rows.push_back(GridTrackSpec{ar.min_size, ar.max_size, ar.is_minmax});
            } else {
                const GravityCssLength auto_row{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                out_model.rows.push_back(GridTrackSpec{auto_row, auto_row, false});
            }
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

    auto build_axis_line_names = [&](bool is_col,
                                     size_t track_count,
                                     size_t rep_start,
                                     size_t rep_end,
                                     const std::vector<std::vector<std::string>>* sg_inherited,
                                     std::vector<std::vector<std::string>>& out_names) {
        out_names.assign(track_count + 1U, {});
        if (sg_inherited != nullptr && !sg_inherited->empty()) {
            const size_t lim = std::min(sg_inherited->size(), out_names.size());
            for (size_t i = 0U; i < lim; ++i) {
                for (const std::string& nm : (*sg_inherited)[i]) out_names[i].push_back(nm);
            }
        }
        const bool sg_decl =
            (cex != nullptr) && (is_col ? cex->grid_is_subgrid_cols : cex->grid_is_subgrid_rows);
        const bool sg_active =
            is_col ? (out_model.subgrid_cols_active || (sg_ov != nullptr && sg_ov->auto_cols_from_span))
                   : (out_model.subgrid_rows_active || (sg_ov != nullptr && sg_ov->auto_rows_from_span));
        if (sg_decl && !sg_active) {
            /* CSS Grid Level 2 §2: non-subgridded `subgrid [...]` falls back to `none` and ignores its line names. */
            return;
        }
        const GravityCssGridNamedLine* raw_lines = nullptr;
        size_t pat_len = 0U;
        size_t exp_before = 0U;
        const size_t raw_cnt = gravity_css_grid_named_lines(
            styles, cbox.dom_node, is_col, &raw_lines, &pat_len, &exp_before);
        if (raw_lines == nullptr || raw_cnt == 0U) return;
        size_t sg_after = 0U;
        size_t area_lines_begin = 0U;
        gravity_css_grid_subgrid_meta(styles, cbox.dom_node, is_col, &sg_after, &area_lines_begin);
        size_t eff_rep_start = rep_start;
        size_t reps = (pat_len > 0U && rep_end > rep_start) ? ((rep_end - rep_start) / pat_len) : 0U;
        if (sg_active && pat_len > 0U) {
            const size_t n_lines = out_names.size();
            const size_t fixed_lines = exp_before + sg_after;
            reps = (fixed_lines < n_lines) ? ((n_lines - fixed_lines) / pat_len) : 0U;
            eff_rep_start = exp_before;
        }
        const size_t eff_rep_end = eff_rep_start + reps * pat_len;
        auto push_ln = [&](size_t idx, const char* nm, size_t nlen, bool is_area) {
            if (nm == nullptr || nlen == 0U || out_names.empty()) return;
            if (idx >= out_names.size()) {
                if (sg_active && is_area) {
                    idx = out_names.size() - 1U;
                } else {
                    return;
                }
            }
            out_names[idx].emplace_back(nm, nlen);
        };
        for (size_t i = 0U; i < raw_cnt; ++i) {
            const GravityCssGridNamedLine& nl = raw_lines[i];
            const bool is_area = (i >= area_lines_begin);
            if (nl.is_in_repeat) {
                if (pat_len > 0U && reps > 0U) {
                    for (size_t r = 0U; r < reps; ++r) {
                        const int64_t idx =
                            static_cast<int64_t>(eff_rep_start + r * pat_len) + nl.line_index;
                        if (idx >= 0) push_ln(static_cast<size_t>(idx), nl.name, nl.name_len, is_area);
                    }
                }
            } else if (nl.is_after_repeat) {
                const int64_t idx = static_cast<int64_t>(eff_rep_end) + nl.line_index;
                if (idx >= 0) push_ln(static_cast<size_t>(idx), nl.name, nl.name_len, is_area);
            } else if (nl.line_index >= 0) {
                push_ln(static_cast<size_t>(nl.line_index), nl.name, nl.name_len, is_area);
            }
        }
    };
    build_axis_line_names(true, out_model.cols.size(), out_model.col_auto_repeat_start,
                          out_model.col_auto_repeat_end,
                          ((out_model.subgrid_cols_active ||
                            (sg_ov != nullptr && sg_ov->auto_cols_from_span)) &&
                           sg_ov != nullptr)
                              ? &sg_ov->col_line_names
                              : nullptr,
                          out_model.col_line_names);
    build_axis_line_names(false, out_model.rows.size(), out_model.row_auto_repeat_start,
                          out_model.row_auto_repeat_end,
                          ((out_model.subgrid_rows_active ||
                            (sg_ov != nullptr && sg_ov->auto_rows_from_span)) &&
                           sg_ov != nullptr)
                              ? &sg_ov->row_line_names
                              : nullptr,
                          out_model.row_line_names);
    /* Clear raw pointer into tree->subgrid_overrides before child placement may mutate the map. */
    sg_ov = nullptr;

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
                                            bool start_is_abs, bool end_is_abs,
                                            size_t raw_explicit_count, int32_t& out_start,
                                            size_t& out_span, bool& has_explicit_start) {
        /* CSS Grid §8.1: negative lines count backward from explicit grid end line (raw_count + 1) */
        const int32_t line_end = static_cast<int32_t>(raw_explicit_count) + 1;
        has_explicit_start = start_is_abs || (raw_start > 0 || raw_start < 0);
        int32_t s_line = raw_start;
        if (!start_is_abs && s_line < 0) s_line = line_end + s_line + 1;

        out_span = 1U;
        if (end_is_span && raw_end < 0) {
            out_span = static_cast<size_t>(-raw_end);
            out_start = has_explicit_start ? (s_line - 1) : 0;
        } else if (raw_end != 0 || end_is_abs) {
            int32_t e_line = raw_end;
            if (!end_is_abs && e_line < 0) e_line = line_end + e_line + 1;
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
        int32_t rs_col = b.style.grid_col_start;
        int32_t re_col = b.style.grid_col_end;
        bool r_cs_span = cs_span;
        bool r_cs_abs = false;
        bool r_ce_abs = false;
        resolve_grid_axis_line_placement(styles, b.dom_node, true, raw_explicit_col_count,
                                         out_model.col_line_names, rs_col, re_col, r_cs_span,
                                         rs_col, re_col, r_cs_span, &r_cs_abs, &r_ce_abs);
        int32_t rs_row = b.style.grid_row_start;
        int32_t re_row = b.style.grid_row_end;
        bool r_rs_span = rs_span;
        bool r_rs_abs = false;
        bool r_re_abs = false;
        resolve_grid_axis_line_placement(styles, b.dom_node, false, raw_explicit_row_count,
                                         out_model.row_line_names, rs_row, re_row, r_rs_span,
                                         rs_row, re_row, r_rs_span, &r_rs_abs, &r_re_abs);
        PendingItemPlacement p;
        p.box = ch;
        resolve_signed_span_and_start(rs_col, re_col, r_cs_span, r_cs_abs, r_ce_abs,
                                      raw_explicit_col_count, p.req_c, p.req_cs, p.has_c);
        resolve_signed_span_and_start(rs_row, re_row, r_rs_span, r_rs_abs, r_re_abs,
                                      raw_explicit_row_count, p.req_r, p.req_rs, p.has_r);
        /* CSS Grid Level 2 §2.1: subgridded axes cannot generate implicit tracks; clamp items
         * to the subgrid's explicit track range BEFORE Step 1-4 placement & cursor tracking. */
        static constexpr size_t kMaxSubgridSpan =
            static_cast<size_t>(std::numeric_limits<int32_t>::max());
        if (cex != nullptr && cex->grid_is_subgrid_cols && raw_explicit_col_count > 0U) {
            const int64_t exp_c_i = static_cast<int64_t>(raw_explicit_col_count);
            if (p.has_c) {
                const int64_t req_cs_i = static_cast<int64_t>(std::min(p.req_cs, kMaxSubgridSpan));
                int64_t end_c = static_cast<int64_t>(p.req_c) + req_cs_i;
                const int64_t clamped_c = std::clamp<int64_t>(static_cast<int64_t>(p.req_c), 0, exp_c_i - 1);
                end_c = std::clamp<int64_t>(end_c, clamped_c + 1, exp_c_i);
                p.req_c = static_cast<int32_t>(clamped_c);
                p.req_cs = static_cast<size_t>(end_c - clamped_c);
            } else {
                p.req_cs = std::min(p.req_cs, raw_explicit_col_count);
            }
        }
        if (cex != nullptr && cex->grid_is_subgrid_rows && raw_explicit_row_count > 0U) {
            const int64_t exp_r_i = static_cast<int64_t>(raw_explicit_row_count);
            if (p.has_r) {
                const int64_t req_rs_i = static_cast<int64_t>(std::min(p.req_rs, kMaxSubgridSpan));
                int64_t end_r = static_cast<int64_t>(p.req_r) + req_rs_i;
                const int64_t clamped_r = std::clamp<int64_t>(static_cast<int64_t>(p.req_r), 0, exp_r_i - 1);
                end_r = std::clamp<int64_t>(end_r, clamped_r + 1, exp_r_i);
                p.req_r = static_cast<int32_t>(clamped_r);
                p.req_rs = static_cast<size_t>(end_r - clamped_r);
            } else {
                p.req_rs = std::min(p.req_rs, raw_explicit_row_count);
            }
        }
        if (p.has_c) min_c_idx = std::min(min_c_idx, p.req_c);
        if (p.has_r) min_r_idx = std::min(min_r_idx, p.req_r);
        pending.push_back(p);
    }

    const int32_t col_off = -min_c_idx;
    const int32_t row_off = -min_r_idx;
    out_model.explicit_col_offset = col_off;
    out_model.explicit_row_offset = row_off;
    if (col_off > 0) {
        /* CSS Grid §7.5: leading implicit tracks cycle grid-auto-columns backwards from explicit start. */
        const GravityCssLength fallback_col{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        const int32_t ac_n = static_cast<int32_t>(auto_col_count);
        for (int32_t i = col_off - 1; i >= 0; --i) {
            const int32_t rel = i - col_off;
            const GridTrackSpec neg_col =
                (ac_n > 0)
                    ? [&]() -> GridTrackSpec {
                        const int32_t ai = ((rel % ac_n) + ac_n) % ac_n;
                        return GridTrackSpec{auto_cols[ai].min_size, auto_cols[ai].max_size,
                                             auto_cols[ai].is_minmax};
                    }()
                    : GridTrackSpec{fallback_col, fallback_col, false};
            out_model.cols.insert(out_model.cols.begin(), neg_col);
        }
        out_model.col_auto_repeat_start += static_cast<size_t>(col_off);
        out_model.col_auto_repeat_end += static_cast<size_t>(col_off);
    }
    if (row_off > 0) {
        const GravityCssLength auto_len{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        const int32_t ar_n = static_cast<int32_t>(auto_row_count);
        for (int32_t i = row_off - 1; i >= 0; --i) {
            const int32_t rel = i - row_off;
            const GridTrackSpec neg_row =
                (ar_n > 0)
                    ? [&]() -> GridTrackSpec {
                        const int32_t ai = ((rel % ar_n) + ar_n) % ar_n;
                        return GridTrackSpec{auto_rows[ai].min_size, auto_rows[ai].max_size,
                                             auto_rows[ai].is_minmax};
                    }()
                    : GridTrackSpec{auto_len, auto_len, false};
            out_model.rows.insert(out_model.rows.begin(), neg_row);
        }
        out_model.row_auto_repeat_start += static_cast<size_t>(row_off);
        out_model.row_auto_repeat_end += static_cast<size_t>(row_off);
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

    size_t cursor_r = 0U;
    size_t cursor_c = 0U;
    const size_t eff_explicit_cols = std::max(explicit_cols + static_cast<size_t>(col_off), out_model.cols.size());
    size_t implicit_max_c = eff_explicit_cols;
    if (!col_flow) {
        for (const PendingItemPlacement& p : pending) {
            if (p.has_c) {
                implicit_max_c = std::max(implicit_max_c, static_cast<size_t>(p.req_c + col_off) + p.req_cs);
            } else {
                implicit_max_c = std::max(implicit_max_c, p.req_cs);
            }
        }
    }
    const bool sg_cols_clamped =
        (cex != nullptr && cex->grid_is_subgrid_cols && raw_explicit_col_count > 0U);
    const bool sg_rows_clamped =
        (cex != nullptr && cex->grid_is_subgrid_rows && raw_explicit_row_count > 0U);
    size_t eff_explicit_rows = std::max(explicit_rows + static_cast<size_t>(row_off), out_model.rows.size());
    if (col_flow) {
        for (const PendingItemPlacement& p : pending) {
            if (p.has_r) {
                eff_explicit_rows = std::max(eff_explicit_rows, static_cast<size_t>(p.req_r + row_off) + p.req_rs);
            } else {
                eff_explicit_rows = std::max(eff_explicit_rows, p.req_rs);
            }
        }
    }
    size_t col_limit_for_row_flow = col_flow ? 0U : implicit_max_c;

    std::vector<GridPlacedItem> placed_items(pending.size());
    std::vector<bool> item_is_placed(pending.size(), false);
    auto place_at_index = [&](size_t idx, size_t r, size_t c) {
        const PendingItemPlacement& p = pending[idx];
        GridPlacedItem gi;
        gi.box = p.box;
        gi.col_span = p.req_cs;
        gi.row_span = p.req_rs;
        gi.row = r;
        gi.col = c;
        gi.has_explicit_col = p.has_c;
        gi.has_explicit_row = p.has_r;
        const GravityComputedStyleExt* pex = box_ext(tree, p.box);
        const bool p_is_subgrid =
            (pex != nullptr) && (pex->grid_is_subgrid_cols || pex->grid_is_subgrid_rows);
        if (p_is_subgrid && !tree->subgrid_overrides.contains(p.box)) {
            const bool p_orth = (is_vertical_writing_mode(pex->writing_mode) != vert_wm);
            SubgridAxisOverride span_ov;
            if (pex->grid_is_subgrid_cols) {
                span_ov.auto_cols_from_span = true;
                span_ov.span_col_count = std::max<size_t>(1U, p_orth ? p.req_rs : p.req_cs);
                span_ov.has_col_gap = true;
                span_ov.col_gap = p_orth ? out_model.row_gap : out_model.col_gap;
            }
            if (pex->grid_is_subgrid_rows) {
                span_ov.auto_rows_from_span = true;
                span_ov.span_row_count = std::max<size_t>(1U, p_orth ? p.req_cs : p.req_rs);
                span_ov.has_row_gap = true;
                span_ov.row_gap = p_orth ? out_model.col_gap : out_model.row_gap;
            }
            tree->subgrid_overrides[p.box] = std::move(span_ov);
            gi.intr = compute_intrinsic_sizes(tree, p.box, opts);
            tree->subgrid_overrides.erase(p.box);
        } else {
            gi.intr = compute_intrinsic_sizes(tree, p.box, opts);
        }
        mark_placed(gi.row, gi.col, gi.row_span, gi.col_span);
        placed_items[idx] = std::move(gi);
        item_is_placed[idx] = true;
    };

    /* CSS Grid §8.5 Step 1: Place items with definite grid positions on BOTH axes */
    for (size_t i = 0U; i < pending.size(); ++i) {
        const PendingItemPlacement& p = pending[i];
        if (p.has_c && p.has_r) {
            place_at_index(i, static_cast<size_t>(p.req_r + row_off), static_cast<size_t>(p.req_c + col_off));
        }
    }
    /* CSS Grid §8.5 Step 2: Place items locked to the primary grid axis (row in row-flow; col in col-flow) */
    std::unordered_map<size_t, size_t> step2_row_cursor;
    std::unordered_map<size_t, size_t> step2_col_cursor;
    for (size_t i = 0U; i < pending.size(); ++i) {
        if (item_is_placed[i]) continue;
        const PendingItemPlacement& p = pending[i];
        if (!col_flow && p.has_r && !p.has_c) {
            const size_t rr = static_cast<size_t>(p.req_r + row_off);
            const size_t max_c =
                (sg_cols_clamped && eff_explicit_cols > p.req_cs) ? (eff_explicit_cols - p.req_cs) : 0U;
            size_t c = dense ? 0U : step2_row_cursor[rr];
            if (sg_cols_clamped && c > max_c) c = max_c;
            while (!can_place(rr, c, p.req_rs, p.req_cs, 0U)) {
                if (sg_cols_clamped && c >= max_c) break;
                ++c;
            }
            place_at_index(i, rr, c);
            if (!dense) {
                step2_row_cursor[rr] =
                    sg_cols_clamped ? std::min(c + p.req_cs, eff_explicit_cols - 1U) : (c + p.req_cs);
            }
        } else if (col_flow && p.has_c && !p.has_r) {
            const size_t cc = static_cast<size_t>(p.req_c + col_off);
            const size_t max_r =
                (sg_rows_clamped && eff_explicit_rows > p.req_rs) ? (eff_explicit_rows - p.req_rs) : 0U;
            size_t r = dense ? 0U : step2_col_cursor[cc];
            if (sg_rows_clamped && r > max_r) r = max_r;
            while (!can_place(r, cc, p.req_rs, p.req_cs, 0U)) {
                if (sg_rows_clamped && r >= max_r) break;
                ++r;
            }
            place_at_index(i, r, cc);
            if (!dense) {
                step2_col_cursor[cc] =
                    sg_rows_clamped ? std::min(r + p.req_rs, eff_explicit_rows - 1U) : (r + p.req_rs);
            }
        }
    }
    /* CSS Grid §8.5 Step 3: Implicit grid tracks created in Steps 1-2 widen the auto-flow limit. */
    if (!col_flow) {
        col_limit_for_row_flow = std::max(col_limit_for_row_flow, max_c_bound);
    } else {
        eff_explicit_rows = std::max(eff_explicit_rows, occupied.size());
    }
    /* CSS Grid §8.5 Step 3-4: Auto-place remaining items in DOM/order sequence with proper cursor advance.
     * CSS Grid Lanes L3 §4.1: auto-placed items stay strictly within the explicit grid-axis
     * tracks and never generate spurious implicit tracks in either axis. */
    const bool gl_col_mode_pl =
        (cex != nullptr && cex->is_grid_lanes && cex->grid_rows_masonry && !out_model.cols.empty());
    const bool gl_row_mode_pl =
        (cex != nullptr && cex->is_grid_lanes && cex->grid_cols_masonry && !out_model.rows.empty());
    size_t gl_auto_c_pl = 0U;
    size_t gl_auto_r_pl = 0U;
    for (size_t i = 0U; i < pending.size(); ++i) {
        if (item_is_placed[i]) continue;
        const PendingItemPlacement& p = pending[i];
        if (gl_col_mode_pl && !p.has_c) {
            const size_t n_c = out_model.cols.size();
            const size_t sp = std::min(std::max<size_t>(1U, p.req_cs), n_c);
            if (gl_auto_c_pl + sp > n_c) gl_auto_c_pl = 0U;
            const size_t sr = p.has_r ? static_cast<size_t>(p.req_r + row_off) : 0U;
            place_at_index(i, sr, gl_auto_c_pl);
            gl_auto_c_pl = (gl_auto_c_pl + sp < n_c) ? (gl_auto_c_pl + sp) : 0U;
            continue;
        }
        if (gl_row_mode_pl && !p.has_r) {
            const size_t n_r = out_model.rows.size();
            const size_t sp = std::min(std::max<size_t>(1U, p.req_rs), n_r);
            if (gl_auto_r_pl + sp > n_r) gl_auto_r_pl = 0U;
            const size_t sc = p.has_c ? static_cast<size_t>(p.req_c + col_off) : 0U;
            place_at_index(i, gl_auto_r_pl, sc);
            gl_auto_r_pl = (gl_auto_r_pl + sp < n_r) ? (gl_auto_r_pl + sp) : 0U;
            continue;
        }
        if (col_flow) {
            const size_t row_lim = std::max(eff_explicit_rows, p.req_rs);
            const size_t max_sc =
                (sg_cols_clamped && eff_explicit_cols > p.req_cs) ? (eff_explicit_cols - p.req_cs) : 0U;
            if (p.has_r) {
                const size_t sr = static_cast<size_t>(p.req_r + row_off);
                size_t sc = dense ? 0U : cursor_c;
                if (!dense && sr < cursor_r) ++sc;
                if (sg_cols_clamped && sc > max_sc) sc = max_sc;
                while (!can_place(sr, sc, p.req_rs, p.req_cs, 0U)) {
                    if (sg_cols_clamped && sc >= max_sc) break;
                    ++sc;
                }
                place_at_index(i, sr, sc);
                if (!dense) {
                    cursor_r = sr + p.req_rs;
                    cursor_c = sc;
                    if (cursor_r >= row_lim) {
                        cursor_r = 0U;
                        ++cursor_c;
                        if (sg_cols_clamped && eff_explicit_cols > 0U) {
                            cursor_c = std::min(cursor_c, eff_explicit_cols - 1U);
                        }
                    }
                }
            } else {
                size_t sr = dense ? 0U : cursor_r;
                size_t sc = dense ? 0U : cursor_c;
                if (sr + p.req_rs > row_lim) {
                    sr = 0U;
                    ++sc;
                }
                if (sg_cols_clamped && sc > max_sc) sc = max_sc;
                while (!can_place(sr, sc, p.req_rs, p.req_cs, 0U)) {
                    ++sr;
                    if (sr + p.req_rs > row_lim) {
                        if (sg_cols_clamped && sc >= max_sc) {
                            sr = std::min(sr, row_lim - std::min(row_lim, p.req_rs));
                            break;
                        }
                        sr = 0U;
                        ++sc;
                    }
                }
                place_at_index(i, sr, sc);
                if (!dense) {
                    cursor_r = sr + p.req_rs;
                    cursor_c = sc;
                    if (cursor_r >= row_lim) {
                        cursor_r = 0U;
                        ++cursor_c;
                        if (sg_cols_clamped && eff_explicit_cols > 0U) {
                            cursor_c = std::min(cursor_c, eff_explicit_cols - 1U);
                        }
                    }
                }
            }
        } else {
            const size_t lim = std::max(col_limit_for_row_flow, p.req_cs);
            const size_t max_sr =
                (sg_rows_clamped && eff_explicit_rows > p.req_rs) ? (eff_explicit_rows - p.req_rs) : 0U;
            if (p.has_c) {
                const size_t sc = static_cast<size_t>(p.req_c + col_off);
                size_t sr = dense ? 0U : cursor_r;
                if (!dense && sc < cursor_c) ++sr;
                if (sg_rows_clamped && sr > max_sr) sr = max_sr;
                while (!can_place(sr, sc, p.req_rs, p.req_cs, 0U)) {
                    if (sg_rows_clamped && sr >= max_sr) break;
                    ++sr;
                }
                place_at_index(i, sr, sc);
                if (!dense) {
                    cursor_r = sr;
                    cursor_c = sc + p.req_cs;
                    if (cursor_c >= lim) {
                        cursor_c = 0U;
                        ++cursor_r;
                        if (sg_rows_clamped && eff_explicit_rows > 0U) {
                            cursor_r = std::min(cursor_r, eff_explicit_rows - 1U);
                        }
                    }
                }
            } else {
                size_t sr = dense ? 0U : cursor_r;
                size_t sc = dense ? 0U : cursor_c;
                if (sc + p.req_cs > lim) {
                    sc = 0U;
                    ++sr;
                }
                if (sg_rows_clamped && sr > max_sr) sr = max_sr;
                while (!can_place(sr, sc, p.req_rs, p.req_cs, lim)) {
                    ++sc;
                    if (sc + p.req_cs > lim) {
                        if (sg_rows_clamped && sr >= max_sr) {
                            sc = std::min(sc, lim - std::min(lim, p.req_cs));
                            break;
                        }
                        sc = 0U;
                        ++sr;
                    }
                }
                place_at_index(i, sr, sc);
                if (!dense) {
                    cursor_r = sr;
                    cursor_c = sc + p.req_cs;
                    if (cursor_c >= lim) {
                        cursor_c = 0U;
                        ++cursor_r;
                        if (sg_rows_clamped && eff_explicit_rows > 0U) {
                            cursor_r = std::min(cursor_r, eff_explicit_rows - 1U);
                        }
                    }
                }
            }
        }
    }
    for (GridPlacedItem& gi : placed_items) out_model.placed.push_back(std::move(gi));

    /* CSS Grid L2 §9.4: empty grids with no in-flow items do not create implicit tracks. */
    size_t final_cols = out_model.placed.empty() ? out_model.cols.size()
                                                 : std::max<size_t>(1U, out_model.cols.size());
    size_t final_rows = out_model.placed.empty() ? out_model.rows.size()
                                                 : std::max<size_t>(1U, out_model.rows.size());
    for (GridPlacedItem& gi : out_model.placed) {
        if ((out_model.subgrid_cols_active || sg_cols_clamped) && !out_model.cols.empty()) {
            gi.col = std::min(gi.col, out_model.cols.size() - 1U);
            gi.col_span = std::min(gi.col_span, out_model.cols.size() - gi.col);
        }
        if ((out_model.subgrid_rows_active || sg_rows_clamped) && !out_model.rows.empty()) {
            gi.row = std::min(gi.row, out_model.rows.size() - 1U);
            gi.row_span = std::min(gi.row_span, out_model.rows.size() - gi.row);
        }
        final_cols = std::max(final_cols, gi.col + gi.col_span);
        final_rows = std::max(final_rows, gi.row + gi.row_span);
    }
    if ((out_model.subgrid_cols_active || sg_cols_clamped) && !out_model.cols.empty()) {
        final_cols = out_model.cols.size();
    }
    if ((out_model.subgrid_rows_active || sg_rows_clamped) && !out_model.rows.empty()) {
        final_rows = out_model.rows.size();
    }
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

float subgrid_edge_gap_delta(size_t idx, size_t span, float sg_gap, float parent_gap) noexcept {
    const float half_diff = (sg_gap - parent_gap) * kHalf;
    float d = 0.0F;
    if (idx > 0U) d += half_diff;
    if (idx + 1U < span) d += half_diff;
    return d;
}

bool subgrid_item_binds_parent_cols(const GravityLayoutTree* tree,
                                    GravityBoxId item_box,
                                    bool parent_vert_wm) noexcept {
    const GravityComputedStyleExt* gex = box_ext(tree, item_box);
    if (gex == nullptr) return false;
    const bool sg_orth = (is_vertical_writing_mode(gex->writing_mode) != parent_vert_wm);
    return sg_orth ? gex->grid_is_subgrid_rows : gex->grid_is_subgrid_cols;
}

struct SubgridSpanContrib {
    size_t start_col = 0U;
    size_t span = 0U;
    float min_w = 0.0F;
    float max_w = 0.0F;
};

void collect_subgrid_col_contribs(GravityLayoutTree* tree,
                                  const GravityStyleTree* styles,
                                  const GridModel& model,
                                  const BoxRecord& cbox,
                                  GravityCssWritingMode c_wm,
                                  float col_avail,
                                  const GravityLayoutOptions& opts,
                                  std::vector<float>& out_col_min,
                                  std::vector<float>& out_col_max,
                                  std::vector<SubgridSpanContrib>* out_spans = nullptr) {
    const size_t num_cols = model.cols.size();
    out_col_min.assign(num_cols, 0.0F);
    out_col_max.assign(num_cols, 0.0F);
    if (num_cols == 0U) return;
    const bool vert_wm = is_vertical_writing_mode(c_wm);
    const bool p_col_rev_sg = is_physical_axis_reversed(c_wm, cbox.style.direction, !vert_wm);
    for (const GridPlacedItem& gi : model.placed) {
        const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
        if (gex == nullptr || gi.col_span == 0U) continue;
        const GravityCssWritingMode sg_wm = gex->writing_mode;
        const bool sg_vert = is_vertical_writing_mode(sg_wm);
        const bool sg_orth = (sg_vert != vert_wm);
        const bool binds_parent_cols = sg_orth ? gex->grid_is_subgrid_rows : gex->grid_is_subgrid_cols;
        if (!binds_parent_cols) continue;

        struct SubgridColFrame {
            GravityBoxId sg_box = GRAVITY_BOX_INVALID;
            size_t col_start = 0U;
            size_t col_span = 0U;
            size_t opp_span = 1U;
            float acc_start_extra = 0.0F;
            float acc_end_extra = 0.0F;
            float acc_gap_left = 0.0F;
            float acc_gap_right = 0.0F;
            float parent_gap = 0.0F;
            float opp_gap = 0.0F;
            bool parent_axis_rev = false;
            bool parent_vert_wm = false;
        };
        std::vector<SubgridColFrame> sg_stack;
        sg_stack.push_back(SubgridColFrame{
            gi.box, gi.col, gi.col_span, std::max<size_t>(1U, gi.row_span),
            0.0F, 0.0F, 0.0F, 0.0F, model.col_gap, model.row_gap, p_col_rev_sg, vert_wm});
        while (!sg_stack.empty()) {
            const SubgridColFrame fr = sg_stack.back();
            sg_stack.pop_back();
            if (fr.col_span == 0U || fr.col_start >= num_cols) continue;
            const GravityComputedStyleExt* fgex = box_ext(tree, fr.sg_box);
            if (fgex == nullptr) continue;
            const BoxRecord& fsgb = tree->boxes[fr.sg_box];
            const GravityCssWritingMode f_wm = fgex->writing_mode;
            const bool f_vert = is_vertical_writing_mode(f_wm);
            const bool f_orth = (f_vert != fr.parent_vert_wm);
            const bool f_binds = f_orth ? fgex->grid_is_subgrid_rows : fgex->grid_is_subgrid_cols;
            if (!f_binds) continue;

            SubgridAxisOverride probe_ov;
            if (f_orth) {
                probe_ov.auto_rows_from_span = true;
                probe_ov.span_row_count = fr.col_span;
                probe_ov.has_row_gap = true;
                probe_ov.row_gap = fr.parent_gap;
                if (fgex->grid_is_subgrid_cols) {
                    probe_ov.auto_cols_from_span = true;
                    probe_ov.span_col_count = fr.opp_span;
                    probe_ov.has_col_gap = true;
                    probe_ov.col_gap = fr.opp_gap;
                }
            } else {
                probe_ov.has_cols = true;
                probe_ov.col_widths.assign(fr.col_span, 0.0F);
                probe_ov.has_col_gap = true;
                probe_ov.col_gap = fr.parent_gap;
                if (fgex->grid_is_subgrid_rows) {
                    probe_ov.auto_rows_from_span = true;
                    probe_ov.span_row_count = fr.opp_span;
                    probe_ov.has_row_gap = true;
                    probe_ov.row_gap = fr.opp_gap;
                }
            }
            const auto prev_it = tree->subgrid_overrides.find(fr.sg_box);
            const bool had_prev = (prev_it != tree->subgrid_overrides.end());
            SubgridAxisOverride prev_ov;
            if (had_prev) prev_ov = prev_it->second;
            tree->subgrid_overrides[fr.sg_box] = probe_ov;
            GridModel sg_model;
            build_grid_model(tree, styles, fr.sg_box, 0.0F, 0.0F, opts, false, sg_model);
            if (had_prev) tree->subgrid_overrides[fr.sg_box] = std::move(prev_ov);
            else tree->subgrid_overrides.erase(fr.sg_box);

            const GravityEdgeSizes sgp = resolve_edges_px(fsgb.style.padding, col_avail);
            const GravityEdgeSizes sgb_e = resolve_edges_px(fsgb.style.border_width, col_avail);
            const GravityEdgeSizes sgm = resolve_edges_px(fsgb.style.margin, col_avail);
            const float raw_lo_extra =
                vert_wm ? (sgp.top + sgb_e.top + sgm.top) : (sgp.left + sgb_e.left + sgm.left);
            const float raw_hi_extra =
                vert_wm ? (sgp.bottom + sgb_e.bottom + sgm.bottom) : (sgp.right + sgb_e.right + sgm.right);
            const float start_extra = fr.acc_start_extra + (p_col_rev_sg ? raw_hi_extra : raw_lo_extra);
            const float end_extra = fr.acc_end_extra + (p_col_rev_sg ? raw_lo_extra : raw_hi_extra);
            const size_t sg_end_pc = std::min(num_cols - 1U, fr.col_start + fr.col_span - 1U);
            out_col_min[fr.col_start] = std::max(out_col_min[fr.col_start], std::max(0.0F, start_extra));
            out_col_max[fr.col_start] = std::max(out_col_max[fr.col_start], std::max(0.0F, start_extra));
            out_col_min[sg_end_pc] = std::max(out_col_min[sg_end_pc], std::max(0.0F, end_extra));
            out_col_max[sg_end_pc] = std::max(out_col_max[sg_end_pc], std::max(0.0F, end_extra));
            if (vert_wm) {
                /* In vertical writing mode parent columns run along physical Y; Pass 1 supplies Y sizes. */
                continue;
            }
            const bool f_axis_rev =
                f_orth ? (f_vert && is_vertical_rl_order(f_wm))
                       : is_physical_axis_reversed(f_wm, fsgb.style.direction, !f_vert);
            const bool same_order = (f_axis_rev == p_col_rev_sg);
            const float gap_used = f_orth ? sg_model.row_gap : sg_model.col_gap;
            const float opp_gap_used = f_orth ? sg_model.col_gap : sg_model.row_gap;
            /* CSS Grid L2 §2.3: interior track edges use the innermost subgrid's gap delta
             * relative to the root parent grid's gap, while exterior edges inherit the
             * enclosing subgrid's boundary gap delta. */
            const float half_diff = (gap_used - model.col_gap) * kHalf;
            for (const GridPlacedItem& sgi : sg_model.placed) {
                const size_t local_idx = f_orth ? sgi.row : sgi.col;
                const size_t local_sp = f_orth ? sgi.row_span : sgi.col_span;
                const size_t local_opp_sp = f_orth ? sgi.col_span : sgi.row_span;
                if (local_sp == 0U || local_idx >= fr.col_span) continue;
                const size_t cl_sp = std::min(local_sp, fr.col_span - local_idx);
                const size_t mapped_i = same_order ? local_idx : (fr.col_span - local_idx - cl_sp);
                const size_t pc = fr.col_start + mapped_i;
                if (pc >= num_cols) continue;
                const GravityComputedStyleExt* sgex = box_ext(tree, sgi.box);
                const bool s_vert = (sgex != nullptr && is_vertical_writing_mode(sgex->writing_mode));
                const bool s_orth_to_f = (s_vert != f_vert);
                const bool s_binds_f_col =
                    (sgex != nullptr &&
                     (f_orth ? (s_orth_to_f ? sgex->grid_is_subgrid_cols : sgex->grid_is_subgrid_rows)
                             : (s_orth_to_f ? sgex->grid_is_subgrid_rows : sgex->grid_is_subgrid_cols)));
                if (s_binds_f_col) {
                    const float c_start_ex = (mapped_i == 0U) ? start_extra : 0.0F;
                    const float c_end_ex = (mapped_i + cl_sp == fr.col_span) ? end_extra : 0.0F;
                    const float c_gap_l = (mapped_i > 0U) ? half_diff : fr.acc_gap_left;
                    const float c_gap_r = (mapped_i + cl_sp < fr.col_span) ? half_diff : fr.acc_gap_right;
                    sg_stack.push_back(SubgridColFrame{
                        sgi.box, pc, cl_sp, std::max<size_t>(1U, local_opp_sp),
                        c_start_ex, c_end_ex, c_gap_l, c_gap_r, gap_used, opp_gap_used,
                        f_axis_rev, f_vert});
                    continue;
                }
                const GravityEdgeSizes sim = resolve_edges_px(tree->boxes[sgi.box].style.margin, col_avail);
                const float m_ax = vert_wm ? (sim.top + sim.bottom) : (sim.left + sim.right);
                float ar_w_floor = 0.0F;
                if (!vert_wm && !f_orth && sgex != nullptr && sgex->has_aspect_ratio &&
                    sgex->aspect_ratio > 0.0F && fgex->grid_is_subgrid_rows) {
                    const BoxRecord& sgb_i = tree->boxes[sgi.box];
                    const bool s_auto_w =
                        (sgb_i.style.width.unit == GRAVITY_LEN_AUTO ||
                         sgb_i.style.width.unit == GRAVITY_LEN_NONE ||
                         sgb_i.style.width.unit == GRAVITY_LEN_STRETCH);
                    const GravityCssAlign s_eff_a =
                        sgb_i.style.has_align_self ? sgb_i.style.align_self : fsgb.style.align_items;
                    const bool s_fills_row =
                        (s_eff_a == GRAVITY_ALIGN_STRETCH) ||
                        (sgb_i.style.height.unit == GRAVITY_LEN_PERCENT &&
                         std::fabs(sgb_i.style.height.value) > kEps);
                    if (s_auto_w && s_fills_row && sgi.row_span >= 1U) {
                        const size_t pr_start = gi.row + sgi.row;
                        const size_t pr_end = std::min(model.rows.size(), pr_start + sgi.row_span);
                        float est_h = model.row_gap * static_cast<float>(pr_end > pr_start + 1U ? (pr_end - pr_start - 1U) : 0U);
                        bool got_h = (pr_end > pr_start);
                        for (size_t pr = pr_start; pr < pr_end; ++pr) {
                            const GridTrackSpec& rtr = model.rows[pr];
                            float rh = -1.0F;
                            if (!rtr.is_minmax && rtr.min_len.unit == GRAVITY_LEN_PX) {
                                rh = std::max(0.0F, rtr.min_len.value);
                            } else if (rtr.is_minmax && rtr.min_len.unit == GRAVITY_LEN_PX &&
                                       rtr.max_len.unit == GRAVITY_LEN_PX &&
                                       std::fabs(rtr.max_len.value - rtr.min_len.value) <= kEps) {
                                rh = std::max(0.0F, rtr.min_len.value);
                            } else {
                                for (const GridPlacedItem& pgi : model.placed) {
                                    if (pgi.box == gi.box || pgi.row != pr || pgi.row_span != 1U) continue;
                                    const BoxRecord& pb = tree->boxes[pgi.box];
                                    if (pb.style.height.unit == GRAVITY_LEN_PX) {
                                        const GravityEdgeSizes pm = resolve_edges_px(pb.style.margin, 0.0F);
                                        const GravityEdgeSizes pp = resolve_edges_px(pb.style.padding, 0.0F);
                                        const GravityEdgeSizes pbr = resolve_edges_px(pb.style.border_width, 0.0F);
                                        const float pchr =
                                            (pb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                                ? 0.0F
                                                : (pp.top + pp.bottom + pbr.top + pbr.bottom);
                                        rh = std::max(rh, pb.style.height.value + pchr + pm.top + pm.bottom);
                                    }
                                }
                            }
                            if (rh < 0.0F) { got_h = false; break; }
                            est_h += rh;
                        }
                        if (got_h && est_h > kEps) {
                            const GravityEdgeSizes sip = resolve_edges_px(sgb_i.style.padding, 0.0F);
                            const GravityEdgeSizes sib = resolve_edges_px(sgb_i.style.border_width, 0.0F);
                            const float sg_v_chr =
                                sgp.top + sgp.bottom + sgb_e.top + sgb_e.bottom + sgm.top + sgm.bottom;
                            const float avail_item_h =
                                std::max(0.0F, est_h - sg_v_chr - sim.top - sim.bottom);
                            const float h_chr = sip.left + sip.right + sib.left + sib.right;
                            const float v_chr = sip.top + sip.bottom + sib.top + sib.bottom;
                            if (sgb_i.style.height.unit == GRAVITY_LEN_PERCENT) {
                                const float pct_h = avail_item_h * (sgb_i.style.height.value * 0.01F);
                                ar_w_floor = (sgb_i.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                                 ? (pct_h * sgex->aspect_ratio)
                                                 : (std::max(0.0F, pct_h) * sgex->aspect_ratio + h_chr);
                            } else {
                                ar_w_floor = (sgb_i.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                                 ? (avail_item_h * sgex->aspect_ratio)
                                                 : (std::max(0.0F, avail_item_h - v_chr) * sgex->aspect_ratio + h_chr);
                            }
                        }
                    }
                }
                const float sgi_min_w = std::max(sgi.intr.min_content_width, ar_w_floor);
                const float sgi_max_w = std::max(sgi.intr.max_content_width, ar_w_floor);
                if (cl_sp == 1U) {
                    const float gap_l = (mapped_i > 0U) ? half_diff : fr.acc_gap_left;
                    const float gap_r = (mapped_i + 1U < fr.col_span) ? half_diff : fr.acc_gap_right;
                    float mn_c = sgi_min_w + m_ax + gap_l + gap_r;
                    float mx_c = sgi_max_w + m_ax + gap_l + gap_r;
                    if (mapped_i == 0U) { mn_c += start_extra; mx_c += start_extra; }
                    if (mapped_i + 1U == fr.col_span) { mn_c += end_extra; mx_c += end_extra; }
                    out_col_min[pc] = std::max(out_col_min[pc], std::max(0.0F, mn_c));
                    out_col_max[pc] = std::max(out_col_max[pc], std::max(0.0F, mx_c));
                } else if (out_spans != nullptr) {
                    float span_d = ((mapped_i > 0U) ? half_diff : fr.acc_gap_left) +
                                   ((mapped_i + cl_sp < fr.col_span) ? half_diff : fr.acc_gap_right);
                    span_d -= (gap_used - model.col_gap) * static_cast<float>(cl_sp - 1U);
                    if (mapped_i == 0U) span_d += start_extra;
                    if (mapped_i + cl_sp == fr.col_span) span_d += end_extra;
                    out_spans->push_back(SubgridSpanContrib{
                        pc, cl_sp,
                        std::max(0.0F, sgi_min_w + m_ax + span_d),
                        std::max(0.0F, sgi_max_w + m_ax + span_d)});
                }
            }
        }
    }
}

} /* namespace */

IntrinsicSizes compute_grid_intrinsic_sizes(const GravityLayoutTree* tree,
                                            GravityBoxId grid_box,
                                            const GravityLayoutOptions& opts) {
    IntrinsicSizes res{};
    if (tree == nullptr || grid_box == GRAVITY_BOX_INVALID) return res;
    const BoxRecord& gb = tree->boxes[grid_box];
    const GravityComputedStyleExt* gex = box_ext(tree, grid_box);
    /* CSS Contain 2 §3.1 & CSS Sizing 4 §4.1: size / inline-size containment overrides grid
     * intrinsic inline size to contain-intrinsic-size (or 0px when none). */
    if (gex != nullptr) {
        const bool is_vert_c = is_vertical_writing_mode(gex->writing_mode);
        const bool size_c = (gex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U;
        const bool inline_c =
            (gex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U;
        if ((!is_vert_c && inline_c) || (is_vert_c && size_c)) {
            const float ci_w = (gex->contain_intrinsic_width.unit == GRAVITY_LEN_PX)
                                   ? gex->contain_intrinsic_width.value
                                   : 0.0F;
            const GravityEdgeSizes pad = resolve_edges_px(gb.style.padding, 0.0F);
            const GravityEdgeSizes brd = resolve_edges_px(gb.style.border_width, 0.0F);
            const float chrome = pad.left + pad.right + brd.left + brd.right;
            return IntrinsicSizes{chrome + ci_w, chrome + ci_w};
        }
    }
    float par_w = 0.0F;
    float par_h = 0.0F;
    if (gb.parent != GRAVITY_BOX_INVALID && gb.parent < tree->boxes.size()) {
        par_w = tree->boxes[gb.parent].content_box.width;
        par_h = tree->boxes[gb.parent].content_box.height;
    }
    if (par_h <= 0.0F) {
        const float def_ph = resolve_parent_definite_height_px(tree, gb);
        if (def_ph > 0.0F) par_h = def_ph;
    }
    const GravityEdgeSizes gb_pad = resolve_edges_px(gb.style.padding, par_w);
    const GravityEdgeSizes gb_brd = resolve_edges_px(gb.style.border_width, par_w);
    const GravityEdgeSizes gb_mrg = resolve_edges_px(gb.style.margin, par_w);
    const float gb_hchr_bb = (gb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                 ? (gb_pad.left + gb_pad.right + gb_brd.left + gb_brd.right)
                                 : 0.0F;
    const float gb_vchr_bb = (gb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                 ? (gb_pad.top + gb_pad.bottom + gb_brd.top + gb_brd.bottom)
                                 : 0.0F;
    const float gb_full_hchr = gb_pad.left + gb_pad.right + gb_brd.left + gb_brd.right;
    const float gb_full_vchr = gb_pad.top + gb_pad.bottom + gb_brd.top + gb_brd.bottom;
    auto eval_hint_axis = [&](GravityCssLength l, float par_b, float bb_chr, float full_chr,
                              float mrg_sum) noexcept -> float {
        if (l.unit == GRAVITY_LEN_PX ||
            ((l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC) && par_b > 0.0F)) {
            return std::max(0.0F, resolve_length_px(l, par_b, 0.0F) - bb_chr);
        }
        if (l.unit == GRAVITY_LEN_STRETCH && par_b > 0.0F) {
            return std::max(0.0F, par_b - full_chr - mrg_sum);
        }
        return -1.0F;
    };
    float hint_avail_w = 0.0F;
    const float hw_hint = eval_hint_axis(gb.style.width, par_w, gb_hchr_bb, gb_full_hchr,
                                         gb_mrg.left + gb_mrg.right);
    const float hmax_hint = eval_hint_axis(gb.style.max_width, par_w, gb_hchr_bb, gb_full_hchr,
                                           gb_mrg.left + gb_mrg.right);
    const float hmin_hint = eval_hint_axis(gb.style.min_width, par_w, gb_hchr_bb, gb_full_hchr,
                                           gb_mrg.left + gb_mrg.right);
    if (hw_hint >= 0.0F) hint_avail_w = hw_hint;
    else if (hmax_hint >= 0.0F) hint_avail_w = hmax_hint;
    if (hmin_hint >= 0.0F) hint_avail_w = std::max(hint_avail_w, hmin_hint);

    float hint_avail_h = 0.0F;
    const float hh_hint = eval_hint_axis(gb.style.height, par_h, gb_vchr_bb, gb_full_vchr,
                                         gb_mrg.top + gb_mrg.bottom);
    const float hmaxh_hint = eval_hint_axis(gb.style.max_height, par_h, gb_vchr_bb, gb_full_vchr,
                                            gb_mrg.top + gb_mrg.bottom);
    const float hminh_hint = eval_hint_axis(gb.style.min_height, par_h, gb_vchr_bb, gb_full_vchr,
                                            gb_mrg.top + gb_mrg.bottom);
    if (hh_hint >= 0.0F) hint_avail_h = hh_hint;
    else if (hmaxh_hint >= 0.0F) hint_avail_h = hmaxh_hint;
    if (hminh_hint >= 0.0F) hint_avail_h = std::max(hint_avail_h, hminh_hint);

    const float gap_avail_w = (hw_hint >= 0.0F || hmax_hint >= 0.0F) ? hint_avail_w : 0.0F;
    const float gap_avail_h = (hh_hint >= 0.0F || hmaxh_hint >= 0.0F) ? hint_avail_h : 0.0F;
    GridModel model;
    build_grid_model(const_cast<GravityLayoutTree*>(tree), tree->styles, grid_box, hint_avail_w,
                     hint_avail_h, opts, false, model);
    if (gex != nullptr && is_vertical_writing_mode(gex->writing_mode)) {
        if (gap_avail_h <= 0.0F &&
            (gb.style.column_gap.unit == GRAVITY_LEN_PERCENT || gb.style.column_gap.unit == GRAVITY_LEN_CALC)) {
            model.col_gap = resolve_box_prop_px(tree, grid_box, "column-gap", gb.style.column_gap, 0.0F, 0.0F);
        }
        if (gap_avail_w <= 0.0F &&
            (gb.style.row_gap.unit == GRAVITY_LEN_PERCENT || gb.style.row_gap.unit == GRAVITY_LEN_CALC)) {
            model.row_gap = resolve_box_prop_px(tree, grid_box, "row-gap", gb.style.row_gap, 0.0F, 0.0F);
        }
    } else {
        if (gap_avail_w <= 0.0F &&
            (gb.style.column_gap.unit == GRAVITY_LEN_PERCENT || gb.style.column_gap.unit == GRAVITY_LEN_CALC)) {
            model.col_gap = resolve_box_prop_px(tree, grid_box, "column-gap", gb.style.column_gap, 0.0F, 0.0F);
        }
        if (gap_avail_h <= 0.0F &&
            (gb.style.row_gap.unit == GRAVITY_LEN_PERCENT || gb.style.row_gap.unit == GRAVITY_LEN_CALC)) {
            model.row_gap = resolve_box_prop_px(tree, grid_box, "row-gap", gb.style.row_gap, 0.0F, 0.0F);
        }
    }
    if (gex != nullptr && is_vertical_writing_mode(gex->writing_mode)) {
        const size_t num_rows = model.rows.size();
        std::vector<float> row_min(num_rows, 0.0F);
        std::vector<float> row_max(num_rows, 0.0F);
        std::vector<float> sg_row_min(num_rows, 0.0F);
        std::vector<float> sg_row_max(num_rows, 0.0F);
        for (const GridPlacedItem& gi : model.placed) {
            const GravityComputedStyleExt* gex_i = box_ext(tree, gi.box);
            if (gex_i == nullptr || gi.row_span == 0U || gi.row >= num_rows) continue;
            const bool sg_orth = (is_vertical_writing_mode(gex_i->writing_mode) != true);
            const bool binds_rows = sg_orth ? gex_i->grid_is_subgrid_cols : gex_i->grid_is_subgrid_rows;
            if (!binds_rows) continue;
            const BoxRecord& sgb = tree->boxes[gi.box];
            SubgridAxisOverride probe_ov;
            if (sg_orth) {
                probe_ov.auto_cols_from_span = true;
                probe_ov.span_col_count = gi.row_span;
                probe_ov.has_col_gap = true;
                probe_ov.col_gap = model.row_gap;
                if (gex_i->grid_is_subgrid_rows) {
                    probe_ov.auto_rows_from_span = true;
                    probe_ov.span_row_count = std::max<size_t>(1U, gi.col_span);
                    probe_ov.has_row_gap = true;
                    probe_ov.row_gap = model.col_gap;
                }
            } else {
                probe_ov.auto_rows_from_span = true;
                probe_ov.span_row_count = gi.row_span;
                probe_ov.has_row_gap = true;
                probe_ov.row_gap = model.row_gap;
                if (gex_i->grid_is_subgrid_cols) {
                    probe_ov.auto_cols_from_span = true;
                    probe_ov.span_col_count = std::max<size_t>(1U, gi.col_span);
                    probe_ov.has_col_gap = true;
                    probe_ov.col_gap = model.col_gap;
                }
            }
            auto* mut_tree = const_cast<GravityLayoutTree*>(tree);
            mut_tree->subgrid_overrides[gi.box] = probe_ov;
            GridModel sg_m;
            build_grid_model(mut_tree, tree->styles, gi.box, 0.0F, 0.0F, opts, false, sg_m);
            mut_tree->subgrid_overrides.erase(gi.box);
            const GravityEdgeSizes sgp = resolve_edges_px(sgb.style.padding, 0.0F);
            const GravityEdgeSizes sgb_e = resolve_edges_px(sgb.style.border_width, 0.0F);
            const GravityEdgeSizes sgm = resolve_edges_px(sgb.style.margin, 0.0F);
            const float start_chr = sgp.left + sgb_e.left + sgm.left;
            const float end_chr = sgp.right + sgb_e.right + sgm.right;
            const size_t sg_end_pr = std::min(num_rows - 1U, gi.row + gi.row_span - 1U);
            sg_row_min[gi.row] = std::max(sg_row_min[gi.row], start_chr);
            sg_row_max[gi.row] = std::max(sg_row_max[gi.row], start_chr);
            sg_row_min[sg_end_pr] = std::max(sg_row_min[sg_end_pr], end_chr);
            sg_row_max[sg_end_pr] = std::max(sg_row_max[sg_end_pr], end_chr);
            const bool sg_vert = is_vertical_writing_mode(gex_i->writing_mode);
            const bool p_row_rev = is_vertical_rl_order(gex->writing_mode);
            const bool sg_axis_rev =
                sg_orth ? is_physical_axis_reversed(gex_i->writing_mode, sgb.style.direction, true)
                        : (sg_vert && is_vertical_rl_order(gex_i->writing_mode));
            const bool same_ord = (sg_axis_rev == p_row_rev);
            const float gap_used = sg_orth ? sg_m.col_gap : sg_m.row_gap;
            for (const GridPlacedItem& sgi : sg_m.placed) {
                const size_t loc_i = sg_orth ? sgi.col : sgi.row;
                const size_t loc_sp = sg_orth ? sgi.col_span : sgi.row_span;
                if (loc_sp == 0U || loc_i >= gi.row_span) continue;
                const size_t cl_sp = std::min(loc_sp, gi.row_span - loc_i);
                const size_t mapped_i = same_ord ? loc_i : (gi.row_span - loc_i - cl_sp);
                const GravityEdgeSizes sim = resolve_edges_px(tree->boxes[sgi.box].style.margin, 0.0F);
                const float mw = sim.left + sim.right;
                if (cl_sp == 1U) {
                    const size_t pr = gi.row + mapped_i;
                    if (pr >= num_rows) continue;
                    const float gap_d = subgrid_edge_gap_delta(mapped_i, gi.row_span, gap_used, model.row_gap);
                    float mn_r = sgi.intr.min_content_width + mw + gap_d;
                    float mx_r = sgi.intr.max_content_width + mw + gap_d;
                    if (mapped_i == 0U) { mn_r += start_chr; mx_r += start_chr; }
                    if (mapped_i + 1U == gi.row_span) { mn_r += end_chr; mx_r += end_chr; }
                    sg_row_min[pr] = std::max(sg_row_min[pr], std::max(0.0F, mn_r));
                    sg_row_max[pr] = std::max(sg_row_max[pr], std::max(0.0F, mx_r));
                }
            }
        }
        for (size_t r = 0U; r < num_rows; ++r) {
            const GridTrackSpec& tr = model.rows[r];
            float intr_mn = sg_row_min[r], intr_mx = sg_row_max[r];
            for (const GridPlacedItem& gi : model.placed) {
                if (gi.row == r && gi.row_span == 1U) {
                    const GravityComputedStyleExt* gex_i = box_ext(tree, gi.box);
                    const bool sg_orth = (gex_i != nullptr) && (is_vertical_writing_mode(gex_i->writing_mode) != true);
                    if (gex_i != nullptr && (sg_orth ? gex_i->grid_is_subgrid_cols : gex_i->grid_is_subgrid_rows)) {
                        continue;
                    }
                    const GravityEdgeSizes gim = resolve_edges_px(tree->boxes[gi.box].style.margin, 0.0F);
                    const float mw = gim.left + gim.right;
                    intr_mn = std::max(intr_mn, gi.intr.min_content_width + mw);
                    intr_mx = std::max(intr_mx, gi.intr.max_content_width + mw);
                }
            }
            if (tr.min_len.unit == GRAVITY_LEN_PX) row_min[r] = tr.min_len.value;
            else if (tr.min_len.unit == GRAVITY_LEN_FR || is_pct_len(tr.min_len)) row_min[r] = intr_mn;
            else row_min[r] = eval_track_min_px(tr, 0.0F, intr_mn, intr_mx);
            const GravityCssLength& mxl = tr.is_minmax ? tr.max_len : tr.min_len;
            if (mxl.unit == GRAVITY_LEN_PX) row_max[r] = mxl.value;
            else if (mxl.unit == GRAVITY_LEN_FR || mxl.unit == GRAVITY_LEN_AUTO ||
                     mxl.unit == GRAVITY_LEN_MAX_CONTENT || is_pct_len(mxl) ||
                     (is_fit_content_track(tr) &&
                      (is_pct_len(tr.max_len) || tr.max_len.unit == GRAVITY_LEN_CALC))) {
                row_max[r] = std::max(row_min[r], intr_mx);
            } else {
                row_max[r] = std::max(row_min[r], eval_track_max_px(tr, 0.0F, intr_mn, intr_mx));
            }
        }
        const float rgap_sum = model.row_gap * static_cast<float>(num_rows > 0U ? num_rows - 1U : 0U);
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.row_span <= 1U || gi.row >= num_rows) continue;
            const GravityComputedStyleExt* gex_i = box_ext(tree, gi.box);
            const bool sg_orth = (gex_i != nullptr) && (is_vertical_writing_mode(gex_i->writing_mode) != true);
            if (gex_i != nullptr && (sg_orth ? gex_i->grid_is_subgrid_cols : gex_i->grid_is_subgrid_rows)) continue;
            const GravityEdgeSizes gim = resolve_edges_px(tree->boxes[gi.box].style.margin, 0.0F);
            const float mw = gim.left + gim.right;
            const float req_mn = gi.intr.min_content_width + mw;
            const float req_mx = std::max(req_mn, gi.intr.max_content_width + mw);
            size_t gaps = 0U, elig_mn = 0U, elig_mx = 0U;
            float sum_mn = 0.0F, sum_mx = 0.0F;
            const size_t r_end = std::min(num_rows, gi.row + gi.row_span);
            for (size_t r = gi.row; r < r_end; ++r) {
                if (r > gi.row) ++gaps;
                sum_mn += row_min[r];
                sum_mx += row_max[r];
                if (effective_min_len(model.rows[r]).unit != GRAVITY_LEN_PX) ++elig_mn;
                if (effective_max_len(model.rows[r]).unit != GRAVITY_LEN_PX) ++elig_mx;
            }
            const float gw = model.row_gap * static_cast<float>(gaps);
            if (elig_mn > 0U && req_mn > sum_mn + gw + 1e-4F) {
                const float add = (req_mn - sum_mn - gw) / static_cast<float>(elig_mn);
                for (size_t r = gi.row; r < r_end; ++r) {
                    if (effective_min_len(model.rows[r]).unit != GRAVITY_LEN_PX) {
                        row_min[r] += add;
                        row_max[r] = std::max(row_max[r], row_min[r]);
                    }
                }
                sum_mx = 0.0F;
                for (size_t r = gi.row; r < r_end; ++r) sum_mx += row_max[r];
            }
            if (elig_mx > 0U && req_mx > sum_mx + gw + 1e-4F) {
                const float add = (req_mx - sum_mx - gw) / static_cast<float>(elig_mx);
                for (size_t r = gi.row; r < r_end; ++r) {
                    if (effective_max_len(model.rows[r]).unit != GRAVITY_LEN_PX) row_max[r] += add;
                }
            }
        }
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
    std::vector<bool> col_has_item(num_cols, false);
    for (const GridPlacedItem& gi : model.placed) {
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) col_has_item[c] = true;
    }
    std::vector<bool> col_collapsed(num_cols, false);
    size_t active_cols = 0U;
    for (size_t c = 0U; c < num_cols; ++c) {
        const bool in_af =
            model.col_auto_fit && c >= model.col_auto_repeat_start && c < model.col_auto_repeat_end;
        col_collapsed[c] = (in_af && !col_has_item[c]);
        if (!col_collapsed[c]) ++active_cols;
    }
    std::vector<float> subgrid_col_min;
    std::vector<float> subgrid_col_max;
    std::vector<SubgridSpanContrib> subgrid_col_spans;
    collect_subgrid_col_contribs(const_cast<GravityLayoutTree*>(tree), tree->styles, model, gb,
                                 (gex != nullptr ? gex->writing_mode : GRAVITY_WM_HORIZONTAL_TB),
                                 0.0F, opts, subgrid_col_min, subgrid_col_max, &subgrid_col_spans);
    std::vector<float> col_min(num_cols, 0.0F);
    std::vector<float> col_max(num_cols, 0.0F);

    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
        const GridTrackSpec& tr = model.cols[c];
        float intr_mn = subgrid_col_min[c], intr_mx = subgrid_col_max[c], intr_pbm = 0.0F;
        bool all_auto_min_clampable = true;
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.col == c && gi.col_span == 1U) {
                if (subgrid_item_binds_parent_cols(tree, gi.box, false)) continue;
                const BoxRecord& gib = tree->boxes[gi.box];
                const GravityComputedStyleExt* gib_ex = box_ext(tree, gi.box);
                const GravityEdgeSizes gim = resolve_edges_px(gib.style.margin, 0.0F);
                const GravityEdgeSizes gip = resolve_edges_px(gib.style.padding, 0.0F);
                const GravityEdgeSizes gibd = resolve_edges_px(gib.style.border_width, 0.0F);
                const float mw = gim.left + gim.right;
                const float pbm = mw + gip.left + gip.right + gibd.left + gibd.right;
                const bool has_auto_w =
                    (gib.style.width.unit == GRAVITY_LEN_AUTO ||
                     gib.style.width.unit == GRAVITY_LEN_NONE ||
                     gib.style.width.unit == GRAVITY_LEN_STRETCH);
                const bool has_auto_min_w =
                    (gib.style.min_width.unit == GRAVITY_LEN_AUTO || gib.style.min_width.unit == GRAVITY_LEN_NONE ||
                     gib_ex == nullptr || !gib_ex->has_explicit_min_width);
                if (!has_auto_w || !has_auto_min_w) all_auto_min_clampable = false;
                float item_min_w = gi.intr.min_content_width;
                float item_max_w = gi.intr.max_content_width;
                if (gib_ex != nullptr && is_vertical_writing_mode(gib_ex->writing_mode) &&
                    gi.row_span >= 1U) {
                    const float est_row_h = estimate_item_row_avail_height(
                        model, gi.row, gi.row_span, hint_avail_h, hint_avail_h > 0.0F,
                        tree, gi.box, &opts, gb.style.align_content);
                    const float orth_w = estimate_orthogonal_vert_item_width(
                        tree, gi.box, est_row_h, opts);
                    if (orth_w > 0.0F) {
                        item_min_w = std::max(item_min_w, orth_w);
                        item_max_w = std::max(item_max_w, orth_w);
                    }
                }
                intr_mn = std::max(intr_mn, item_min_w + mw);
                intr_mx = std::max(intr_mx, item_max_w + mw);
                intr_pbm = std::max(intr_pbm, pbm);
            }
        }
        if (tr.min_len.unit == GRAVITY_LEN_PX) col_min[c] = tr.min_len.value;
        else if (tr.min_len.unit == GRAVITY_LEN_FR || is_pct_len(tr.min_len)) col_min[c] = intr_mn;
        else col_min[c] = eval_track_min_px(tr, 0.0F, intr_mn, intr_mx);

        const GravityCssLength& mxl = tr.is_minmax ? tr.max_len : tr.min_len;
        if (all_auto_min_clampable &&
            tr.is_minmax && tr.min_len.unit == GRAVITY_LEN_AUTO && mxl.unit == GRAVITY_LEN_PX) {
            col_min[c] = std::min(col_min[c], std::max(intr_pbm, mxl.value));
        }
        if (mxl.unit == GRAVITY_LEN_PX) col_max[c] = std::max(col_min[c], mxl.value);
        else if (mxl.unit == GRAVITY_LEN_FR || mxl.unit == GRAVITY_LEN_AUTO ||
                 mxl.unit == GRAVITY_LEN_MAX_CONTENT || is_pct_len(mxl) ||
                 (is_fit_content_track(tr) &&
                  (is_pct_len(tr.max_len) || tr.max_len.unit == GRAVITY_LEN_CALC))) {
            col_max[c] = std::max(col_min[c], intr_mx);
        } else {
            col_max[c] = std::max(col_min[c], eval_track_max_px(tr, 0.0F, intr_mn, intr_mx));
        }
    }
    /* CSS Grid §11.5.2: Distribute spanning item intrinsic contributions across intrinsic/percent tracks. */
    size_t intr_max_span = 1U;
    for (const GridPlacedItem& gi : model.placed) intr_max_span = std::max(intr_max_span, gi.col_span);
    for (const SubgridSpanContrib& sc : subgrid_col_spans) intr_max_span = std::max(intr_max_span, sc.span);
    auto apply_intr_span = [&](size_t s_col, size_t s_span, float req_mn, float req_mx) {
        size_t gaps = 0U;
        bool prev_a = false;
        float sum_mn = 0.0F;
        std::vector<size_t> elig_mn, elig_mx_min, elig_mx_max;
        for (size_t c = s_col; c < s_col + s_span && c < num_cols; ++c) {
            if (col_collapsed[c]) continue;
            if (prev_a) ++gaps;
            prev_a = true;
            sum_mn += col_min[c];
            const GridTrackSpec& tr = model.cols[c];
            const auto u_mn = effective_min_len(tr).unit;
            const auto u_mx = effective_max_len(tr).unit;
            if (u_mn != GRAVITY_LEN_PX) elig_mn.push_back(c);
            if (u_mx == GRAVITY_LEN_MIN_CONTENT) {
                elig_mx_min.push_back(c);
            } else if (u_mx != GRAVITY_LEN_PX) {
                elig_mx_max.push_back(c);
            }
        }
        const float gap_w = model.col_gap * static_cast<float>(gaps);
        if (!elig_mn.empty() && req_mn > sum_mn + gap_w + kEps) {
            const float extra = (req_mn - sum_mn - gap_w) / static_cast<float>(elig_mn.size());
            for (size_t c : elig_mn) {
                col_min[c] += extra;
                col_max[c] = std::max(col_max[c], col_min[c]);
            }
        }
        /* CSS Grid §11.5.2: Distribute spanning item intrinsic contributions to growth limits
         * measured against track base sizes (item-incurred increase), keeping min-content-capped
         * tracks limited to min-content contributions and max-content/auto tracks accepting
         * max-content contributions. */
        float post_sum_mn = 0.0F;
        for (size_t c = s_col; c < s_col + s_span && c < num_cols; ++c) {
            if (!col_collapsed[c]) post_sum_mn += col_min[c];
        }
        if (!elig_mx_min.empty() && req_mn > post_sum_mn + gap_w + kEps) {
            const float extra = (req_mn - post_sum_mn - gap_w) / static_cast<float>(elig_mx_min.size());
            for (size_t c : elig_mx_min) col_max[c] = std::max(col_max[c], col_min[c] + extra);
        }
        if (!elig_mx_max.empty()) {
            /* Subtract any space already covered by tracks whose limit exceeded their base
             * only when no track in the span is unbounded? Per §11.5.2.3/§11.5.4, distribute
             * (req_mx - post_sum_mn - gap_w) across all intrinsic-max tracks (max/auto/fr/%),
             * taking max against each track's existing growth limit. */
            const float target = req_mx - post_sum_mn - gap_w;
            if (target > kEps) {
                const float extra = target / static_cast<float>(elig_mx_max.size());
                for (size_t c : elig_mx_max) col_max[c] = std::max(col_max[c], col_min[c] + extra);
            }
        }
    };
    for (size_t sp = 2U; sp <= intr_max_span; ++sp) {
        for (const GridPlacedItem& gi : model.placed) {
            if (gi.col_span != sp) continue;
            if (subgrid_item_binds_parent_cols(tree, gi.box, false)) continue;
            const GravityEdgeSizes gim = resolve_edges_px(tree->boxes[gi.box].style.margin, 0.0F);
            const float mw = gim.left + gim.right;
            const float req_mn = gi.intr.min_content_width + mw;
            const float req_mx = std::max(req_mn, gi.intr.max_content_width + mw);
            apply_intr_span(gi.col, gi.col_span, req_mn, req_mx);
        }
        for (const SubgridSpanContrib& sc : subgrid_col_spans) {
            if (sc.span == sp) apply_intr_span(sc.start_col, sc.span, sc.min_w, std::max(sc.min_w, sc.max_w));
        }
    }
    const float gap_sum = model.col_gap * static_cast<float>(active_cols > 1U ? active_cols - 1U : 0U);
    float max_fr_ratio = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
        const float fw = track_fr(model.cols[c]);
        if (fw > 0.0F) max_fr_ratio = std::max(max_fr_ratio, col_max[c] / fw);
    }
    res.min_content_width = gap_sum;
    res.max_content_width = gap_sum;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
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
                           float& out_used_height,
                           float cb_content_height) {
    const BoxRecord cbox = tree->boxes[container];
    const GravityComputedStyleExt* cont_fex = box_ext(tree, container);
    const GravityCssWritingMode cont_wm =
        (cont_fex != nullptr) ? cont_fex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool cont_is_vert = is_vertical_writing_mode(cont_wm);
    /* CSS Contain 2 §3.1 & CSS Sizing 4 §4.1: size containment fixes intrinsic height to
     * contain-intrinsic-height (or 0px) when height is auto. */
    const bool flex_size_c = (cont_fex != nullptr && (cont_fex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U);
    const bool flex_inline_c =
        (cont_fex != nullptr &&
         (cont_fex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U);
    const bool flex_y_contained = (!cont_is_vert && flex_size_c) || (cont_is_vert && flex_inline_c);
    const bool orig_flex_def_h = has_definite_height;
    float flex_contained_h = 0.0F;
    if (flex_y_contained && !has_definite_height) {
        const float raw_ci_h =
            (cont_fex->contain_intrinsic_height.unit == GRAVITY_LEN_PX)
                ? cont_fex->contain_intrinsic_height.value
                : 0.0F;
        flex_contained_h = clamp_dimension_box(tree, container, false, raw_ci_h,
                                               cbox.style.min_height, cbox.style.max_height,
                                               std::max(0.0F, cb_content_height), nullptr);
        content_height = flex_contained_h;
        has_definite_height = true;
    }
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
    const GravityComputedStyleExt* pex_c =
        (cbox.parent != GRAVITY_BOX_INVALID) ? box_ext(tree, cbox.parent) : nullptr;
    const bool parent_is_vert = (pex_c != nullptr && is_vertical_writing_mode(pex_c->writing_mode));
    const bool orth_vert_cont = (cont_is_vert && !parent_is_vert);
    const bool has_explicit_w =
        (cbox.style.width.unit != GRAVITY_LEN_AUTO && cbox.style.width.unit != GRAVITY_LEN_NONE) ||
        cbox.is_stretched_grid_item;
    const bool parent_flex_or_grid =
        (cbox.parent != GRAVITY_BOX_INVALID &&
         (tree->boxes[cbox.parent].kind == GRAVITY_BOX_FLEX ||
          tree->boxes[cbox.parent].kind == GRAVITY_BOX_GRID));
    const bool vert_shrink_cross_w =
        (!is_row && cont_is_vert && !has_explicit_w &&
         (!parent_flex_or_grid || (tree->boxes[cbox.parent].kind == GRAVITY_BOX_GRID &&
                                   cbox.style.flex_wrap != GRAVITY_FLEX_NOWRAP)));
    const bool lc_vert_unbounded_w =
        (cont_fex != nullptr && cont_fex->line_clamp > 0U && is_row && cont_is_vert && !has_explicit_w);
    const bool vert_shrink_main_w =
        (is_row && orth_vert_cont && !has_explicit_w && !parent_flex_or_grid) || lc_vert_unbounded_w;
    bool has_definite_main = is_row ? !vert_shrink_main_w : has_definite_height;
    const GravityEdgeSizes cpad = resolve_edges_px(cbox.style.padding, content_width);
    const GravityEdgeSizes cbrd = resolve_edges_px(cbox.style.border_width, content_width);
    const float cv_chrome = cpad.top + cpad.bottom + cbrd.top + cbrd.bottom;
    auto resolve_cont_h_bound = [&](GravityCssLength len, const char* prop, float fallback_val) -> float {
        if (len.unit == GRAVITY_LEN_NONE || len.unit == GRAVITY_LEN_AUTO) return fallback_val;
        const bool has_cb_h = (cb_content_height >= 0.0F);
        if (!has_cb_h && (len.unit == GRAVITY_LEN_PERCENT || len.unit == GRAVITY_LEN_CALC)) {
            if (len.unit == GRAVITY_LEN_PERCENT || std::fabs(len.percent) > kEps) return fallback_val;
        }
        float v = resolve_box_prop_px(tree, container, prop, len,
                                      has_cb_h ? cb_content_height : 0.0F, fallback_val);
        if (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX && v < kInfinitySize) {
            v = std::max(0.0F, v - cv_chrome);
        }
        return std::max(0.0F, v);
    };
    const bool is_fs_flex = is_fieldset_element(tree, container);
    const GravityBoxId fs_legend_box =
        is_fs_flex ? find_fieldset_rendered_legend(tree, container) : GRAVITY_BOX_INVALID;
    const float raw_cont_min_h_bound = resolve_cont_h_bound(cbox.style.min_height, "min-height", 0.0F);
    const float cont_min_h_bound = is_fs_flex ? 0.0F : raw_cont_min_h_bound;
    float wrap_max_main = kInfinitySize;
    bool has_wrap_max_main = false;
    {
        const float max_hb = resolve_cont_h_bound(cbox.style.max_height, "max-height", kInfinitySize);
        wrap_max_main = std::max(cont_min_h_bound, max_hb);
        has_wrap_max_main = (!is_row && wrap_max_main < kInfinitySize && !is_fs_flex);
    }
    const float gap_inline_base =
        cont_is_vert ? (has_definite_height ? content_height : 0.0F) : content_width;
    const float gap_block_base =
        cont_is_vert ? (has_explicit_w ? content_width : 0.0F)
                     : (has_definite_height ? content_height : 0.0F);
    float main_gap =
        resolve_box_prop_px(tree, container, raw_is_row ? "column-gap" : "row-gap",
                            raw_is_row ? cbox.style.column_gap : cbox.style.row_gap,
                            raw_is_row ? gap_inline_base : gap_block_base, 0.0F);
    const float cross_gap =
        resolve_box_prop_px(tree, container, raw_is_row ? "row-gap" : "column-gap",
                            raw_is_row ? cbox.style.row_gap : cbox.style.column_gap,
                            raw_is_row ? gap_block_base : gap_inline_base, 0.0F);
    float avail_main =
        is_row ? (vert_shrink_main_w ? 0.0F : content_width) : (has_definite_height ? content_height : 0.0F);
    float wrap_limit_main =
        has_definite_main ? (has_wrap_max_main ? std::min(avail_main, wrap_max_main) : avail_main)
                          : (has_wrap_max_main ? wrap_max_main : 0.0F);
    bool has_wrap_limit =
        (has_definite_main || has_wrap_max_main) &&
        (wrap_limit_main > 0.0F || (!is_row && has_definite_main && wrap_limit_main >= 0.0F &&
                                    cbox.style.flex_wrap != GRAVITY_FLEX_NOWRAP));

    std::vector<GravityBoxId> children;
    std::vector<GravityBoxId> oof_children;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        if (ch == fs_legend_box) continue;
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
        out_used_height = (flex_y_contained && !orig_flex_def_h) ? flex_contained_h
                                                                 : (is_row ? editable_line : 0.0F);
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
        b.padding = resolve_box_edges_px(tree, ch, false, content_width);
        b.border = resolve_edges_px(b.style.border_width, content_width);
        b.margin = resolve_box_edges_px(tree, ch, true, content_width);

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

        const bool has_cs_fb =
            (ex != nullptr && tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
             (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_FLEX_BASIS)) != 0U);
        const bool is_content_fb = (ex != nullptr && ex->flex_basis_content);
        const bool has_explicit_basis =
            has_cs_fb || is_content_fb ||
            (b.style.flex_basis.unit != GRAVITY_LEN_AUTO && b.style.flex_basis.unit != GRAVITY_LEN_NONE);
        const uint8_t main_cs_slot = is_row ? static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH)
                                            : static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_HEIGHT);
        const bool has_cs_main =
            (ex != nullptr && tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
             (ex->calc_size_mask & static_cast<uint8_t>(1U << main_cs_slot)) != 0U);
        bool basis_is_auto_ref = (has_cs_fb && !is_content_fb && b.style.flex_basis.unit == GRAVITY_LEN_AUTO);
        const GravityCssLength basis_len =
            (has_explicit_basis && !basis_is_auto_ref)
                ? b.style.flex_basis
                : (is_row ? b.style.width : b.style.height);
        const char* basis_prop =
            (has_explicit_basis && !basis_is_auto_ref) ? "flex-basis" : (is_row ? "width" : "height");
        const bool eval_main_cs = (!has_explicit_basis || basis_is_auto_ref) && has_cs_main;

        /* CSS Flexbox §9.2 Case E: flex base size ignores the item's own min/max clamping. */
        const bool ignore_w_intr =
            eval_main_cs ||
            (has_explicit_basis && !basis_is_auto_ref &&
             (is_content_fb || basis_len.unit == GRAVITY_LEN_MIN_CONTENT ||
              basis_len.unit == GRAVITY_LEN_MAX_CONTENT ||
              basis_len.unit == GRAVITY_LEN_FIT_CONTENT));
        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, ch, opts, ignore_w_intr, false);
        const bool basis_is_pct_indef =
            !has_definite_main && !has_cs_fb && !eval_main_cs &&
            (basis_len.unit == GRAVITY_LEN_PERCENT || basis_len.unit == GRAVITY_LEN_CALC);
        const bool is_bb_item = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        float measured_col_auto_h = 0.0F;
        const GravityCssAlign item_cross_align =
            b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
        const bool item_w_auto = (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
        const bool item_h_auto = (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE);
        const bool item_stretches_w =
            (!is_row &&
             ((item_w_auto && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
               item_cross_align == GRAVITY_ALIGN_STRETCH &&
               !it.margin_cross_start_auto && !it.margin_cross_end_auto) ||
              b.style.width.unit == GRAVITY_LEN_STRETCH));
        const bool item_stretches_h =
            (is_row && has_definite_height &&
             ((item_h_auto && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
               item_cross_align == GRAVITY_ALIGN_STRETCH &&
               !it.margin_cross_start_auto && !it.margin_cross_end_auto) ||
              b.style.height.unit == GRAVITY_LEN_STRETCH));
        const bool row_stretched_pct_cross =
            (item_stretches_h && item_w_auto && has_pct_height_subtree(tree, ch));
        auto measure_row_stretched_cross_w = [&](GravityCssLength w_kw) -> float {
            const GravityCssLength sv_w = tree->boxes[ch].style.width;
            const GravityCssLength sv_h = tree->boxes[ch].style.height;
            const bool sv_pre_h = tree->boxes[ch].oof_height_pre_resolved;
            const float raw_str_h = std::max(0.0F, content_height - it.outer_cross_chrome);
            const float str_ch = clamp_dimension_box(tree, ch, false, raw_str_h, b.style.min_height,
                                                     b.style.max_height, content_height, nullptr);
            tree->boxes[ch].style.width = w_kw;
            tree->boxes[ch].style.height = GravityCssLength{
                GRAVITY_LEN_PX, is_bb_item ? (str_ch + it.content_cross_chrome) : str_ch, 0.0F};
            tree->boxes[ch].oof_height_pre_resolved = true;
            run_item_box_layout(ch, it.outer_margin, content_width, content_height, false);
            const float out_cw = tree->boxes[ch].content_box.width;
            tree->boxes[ch].oof_height_pre_resolved = sv_pre_h;
            tree->boxes[ch].style.width = sv_w;
            tree->boxes[ch].style.height = sv_h;
            return out_cw;
        };
        if (is_content_fb) {
            if (!is_row) {
                const GravityCssLength sv_h = tree->boxes[ch].style.height;
                tree->boxes[ch].style.height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                run_item_box_layout(ch, it.outer_margin, content_width, content_height, item_stretches_w);
                it.base_main = tree->boxes[ch].content_box.height;
                tree->boxes[ch].style.height = sv_h;
            } else if (row_stretched_pct_cross) {
                it.base_main = measure_row_stretched_cross_w(
                    GravityCssLength{GRAVITY_LEN_MAX_CONTENT, 0.0F, 0.0F});
            } else {
                it.base_main = std::max(0.0F, intr.max_content_width - it.content_main_chrome);
            }
            measured_col_auto_h = it.base_main;
        } else if (!basis_is_pct_indef &&
            (basis_len.unit == GRAVITY_LEN_MIN_CONTENT ||
             basis_len.unit == GRAVITY_LEN_MAX_CONTENT ||
             basis_len.unit == GRAVITY_LEN_FIT_CONTENT ||
             basis_len.unit == GRAVITY_LEN_STRETCH)) {
            const float min_m = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
            const float max_m = std::max(min_m, intr.max_content_width - it.content_main_chrome);
            if (!is_row) {
                const GravityCssLength sv_h = tree->boxes[ch].style.height;
                const bool sv_pre_v = tree->boxes[ch].oof_height_pre_resolved;
                tree->boxes[ch].style.height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                const bool is_vert_b = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
                if (basis_len.unit == GRAVITY_LEN_STRETCH && has_definite_main) {
                    run_item_box_layout(ch, it.outer_margin, content_width, content_height, true);
                    it.base_main = std::max(0.0F, avail_main - it.outer_main_chrome);
                } else if (is_vert_b && (basis_len.unit == GRAVITY_LEN_MAX_CONTENT ||
                                         basis_len.unit == GRAVITY_LEN_MIN_CONTENT ||
                                         basis_len.unit == GRAVITY_LEN_FIT_CONTENT)) {
                    auto measure_v_il = [&](float h_budget) -> float {
                        tree->boxes[ch].oof_height_pre_resolved = (h_budget == 0.0F);
                        run_item_box_layout(ch, it.outer_margin, content_width, h_budget, true);
                        return tree->boxes[ch].content_box.height;
                    };
                    if (basis_len.unit == GRAVITY_LEN_MIN_CONTENT) {
                        it.base_main = measure_v_il(0.0F);
                    } else if (basis_len.unit == GRAVITY_LEN_MAX_CONTENT) {
                        it.base_main = measure_v_il(-1.0F);
                    } else {
                        const float min_v = measure_v_il(0.0F);
                        const float max_v = std::max(min_v, measure_v_il(-1.0F));
                        const float avail_m = std::max(0.0F, avail_main - it.outer_main_chrome);
                        it.base_main = std::max(min_v, std::min(max_v, avail_m));
                    }
                } else {
                    run_item_box_layout(ch, it.outer_margin, content_width, content_height, true);
                    it.base_main = tree->boxes[ch].content_box.height;
                }
                tree->boxes[ch].oof_height_pre_resolved = sv_pre_v;
                tree->boxes[ch].style.height = sv_h;
            } else if (basis_len.unit == GRAVITY_LEN_STRETCH) {
                it.base_main = std::max(0.0F, avail_main - it.outer_main_chrome);
            } else if (row_stretched_pct_cross) {
                const float mn_w = measure_row_stretched_cross_w(
                    GravityCssLength{GRAVITY_LEN_MIN_CONTENT, 0.0F, 0.0F});
                const float mx_w = std::max(mn_w, measure_row_stretched_cross_w(
                    GravityCssLength{GRAVITY_LEN_MAX_CONTENT, 0.0F, 0.0F}));
                if (basis_len.unit == GRAVITY_LEN_MIN_CONTENT) it.base_main = mn_w;
                else if (basis_len.unit == GRAVITY_LEN_MAX_CONTENT) it.base_main = mx_w;
                else {
                    const float avail_m = std::max(0.0F, avail_main - it.outer_main_chrome);
                    it.base_main = std::max(mn_w, std::min(mx_w, avail_m));
                }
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
            if (is_bb_item) {
                bm = std::max(0.0F, bm - it.content_main_chrome);
            }
            it.base_main = bm;
            const auto ov_clip_ok = [](GravityCssOverflow ov) noexcept -> bool {
                return ov == GRAVITY_OVERFLOW_VISIBLE || ov == GRAVITY_OVERFLOW_CLIP;
            };
            const GravityCssOverflow col_ov_y_e = (ex != nullptr) ? ex->overflow_y : GRAVITY_OVERFLOW_VISIBLE;
            const GravityCssOverflow col_ov_x_e = (ex != nullptr) ? ex->overflow_x : GRAVITY_OVERFLOW_VISIBLE;
            if (!is_row && ov_clip_ok(b.style.overflow_y) && ov_clip_ok(b.style.overflow_x) &&
                ov_clip_ok(col_ov_y_e) && ov_clip_ok(col_ov_x_e)) {
                const GravityCssLength sv_h = tree->boxes[ch].style.height;
                tree->boxes[ch].style.height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                run_item_box_layout(ch, it.outer_margin, content_width, content_height, item_stretches_w);
                measured_col_auto_h = tree->boxes[ch].content_box.height;
                tree->boxes[ch].style.height = sv_h;
            }
        } else {
            const GravityCssLength sv_w_indef = tree->boxes[ch].style.width;
            const GravityCssLength sv_h_indef = tree->boxes[ch].style.height;
            if (row_stretched_pct_cross) {
                const float raw_str_h = std::max(0.0F, content_height - it.outer_cross_chrome);
                const float str_ch = clamp_dimension_box(tree, ch, false, raw_str_h, b.style.min_height,
                                                         b.style.max_height, content_height, nullptr);
                tree->boxes[ch].style.width = GravityCssLength{GRAVITY_LEN_MAX_CONTENT, 0.0F, 0.0F};
                tree->boxes[ch].style.height = GravityCssLength{
                    GRAVITY_LEN_PX, is_bb_item ? (str_ch + it.content_cross_chrome) : str_ch, 0.0F};
            } else if (!is_row && !has_definite_main &&
                       (sv_h_indef.unit == GRAVITY_LEN_PERCENT ||
                        (sv_h_indef.unit == GRAVITY_LEN_CALC && std::fabs(sv_h_indef.percent) > kEps))) {
                tree->boxes[ch].style.height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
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
            const bool sv_pre_col_h = tree->boxes[ch].oof_height_pre_resolved;
            if ((!is_row && (eval_main_cs || has_cs_fb)) || row_stretched_pct_cross) {
                tree->boxes[ch].oof_height_pre_resolved = true;
            }
            run_item_box_layout(ch, it.outer_margin, eff_pass1_w, eff_pass1_h,
                                use_bal_w ? false : item_stretches_w);
            tree->boxes[ch].oof_height_pre_resolved = sv_pre_col_h;
            tree->boxes[ch].style.width = sv_w_indef;
            tree->boxes[ch].style.height = sv_h_indef;
            measured_col_auto_h = tree->boxes[ch].content_box.height;
            const bool vert_row_measured =
                (is_row && ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
                 !b.has_intrinsic_hint &&
                 (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE));
            it.base_main = is_row ? ((vert_row_measured || row_stretched_pct_cross)
                                         ? tree->boxes[ch].content_box.width
                                         : std::max(0.0F, intr.max_content_width - it.content_main_chrome))
                                  : measured_col_auto_h;
        }
        if (eval_main_cs) {
            const float basis_in = is_bb_item ? (it.base_main + it.content_main_chrome) : it.base_main;
            float cs_m = basis_in;
            const float pct_m = has_definite_main ? avail_main : 0.0F;
            if (gravity_css_eval_calc_size_slot(tree->styles, b.dom_node, main_cs_slot, basis_in,
                                                pct_m, &cs_m)) {
                it.base_main = is_bb_item ? std::max(0.0F, cs_m - it.content_main_chrome) : cs_m;
            }
        }
        if (has_cs_fb) {
            const float basis_in = is_bb_item ? (it.base_main + it.content_main_chrome) : it.base_main;
            float cs_fb = basis_in;
            const float pct_m = has_definite_main ? avail_main : 0.0F;
            if (gravity_css_eval_calc_size_slot(tree->styles, b.dom_node,
                                                GRAVITY_CALCSIZE_SLOT_FLEX_BASIS, basis_in,
                                                pct_m, &cs_fb)) {
                it.base_main = is_bb_item ? std::max(0.0F, cs_fb - it.content_main_chrome) : cs_fb;
            }
        }

        const GravityComputedStyleExt* iex_min = box_ext(tree, ch);
        const float item_ratio = effective_box_aspect_ratio(b, iex_min);
        const GravityCssAlign item_ca = b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
        /* CSS Flexbox §7.2.1: `flex-basis:auto` defers to the main-size property, so the content
         * size is the basis only when that property is itself `auto`. */
        const bool is_content_basis =
            (!has_explicit_basis &&
             (is_row ? (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE)
                     : (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE ||
                        basis_is_pct_indef)));
        if (is_content_basis && item_ratio > 0.0F) {
            const GravityCssLength csz_l = is_row ? b.style.height : b.style.width;
            const GravityCssLength cmin_l = is_row ? b.style.min_height : b.style.min_width;
            const GravityCssLength cmax_l = is_row ? b.style.max_height : b.style.max_width;
            const float cbasis = is_row ? (has_definite_height ? content_height : 0.0F) : content_width;
            const bool stretch_cross =
                ((is_row && csz_l.unit == GRAVITY_LEN_STRETCH && has_definite_height) ||
                 (!is_row && csz_l.unit == GRAVITY_LEN_STRETCH) ||
                 (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP && item_ca == GRAVITY_ALIGN_STRETCH &&
                  !it.margin_cross_start_auto && !it.margin_cross_end_auto &&
                  (csz_l.unit == GRAVITY_LEN_AUTO || csz_l.unit == GRAVITY_LEN_NONE) &&
                  (is_row ? has_definite_height : true)));
            const bool expl_def_cross =
                (csz_l.unit == GRAVITY_LEN_PX ||
                 ((csz_l.unit == GRAVITY_LEN_PERCENT || csz_l.unit == GRAVITY_LEN_CALC) && cbasis > 0.0F));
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
            if (stretch_cross || expl_def_cross) {
                float raw_cross_c =
                    stretch_cross
                        ? std::max(0.0F, cbasis - it.outer_cross_chrome)
                        : resolve_box_prop_px(tree, ch, is_row ? "height" : "width", csz_l, cbasis, 0.0F);
                if (!stretch_cross && b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    raw_cross_c = std::max(0.0F, raw_cross_c - it.content_cross_chrome);
                }
                const float eff_def_c = std::clamp(raw_cross_c, cmn, std::max(cmn, cmx));
                float ratio_main = is_row ? (eff_def_c * item_ratio) : (eff_def_c / item_ratio);
                if (!b.has_intrinsic_hint && is_row) {
                    const float min_c = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
                    ratio_main = std::max(ratio_main, min_c);
                }
                it.base_main = ratio_main;
            } else if (b.has_intrinsic_hint && (cmn > 0.0F || cmx < kInfinitySize) &&
                       (is_row ? (b.style.width.unit == GRAVITY_LEN_AUTO ||
                                  b.style.width.unit == GRAVITY_LEN_NONE)
                               : (b.style.height.unit == GRAVITY_LEN_AUTO ||
                                  b.style.height.unit == GRAVITY_LEN_NONE))) {
                /* CSS 2.1 §10.4 constraint-violation table: with an automatic cross size, the
                 * natural size implied by the ratio is clamped on the cross axis and the result
                 * is transferred back to the main axis. */
                const float natural_cross = is_row ? (it.base_main / item_ratio) : (it.base_main * item_ratio);
                const float eff_cross = std::clamp(natural_cross, cmn, std::max(cmn, cmx));
                if (eff_cross != natural_cross) {
                    it.base_main = is_row ? (eff_cross * item_ratio) : (eff_cross / item_ratio);
                }
            }
        }

        const GravityCssLength min_l = is_row ? b.style.min_width : b.style.min_height;
        const GravityCssLength max_l = is_row ? b.style.max_width : b.style.max_height;
        const bool has_explicit_min =
            ex != nullptr ? (is_row ? ex->has_explicit_min_width : ex->has_explicit_min_height) : false;
        if (has_definite_main ? (max_l.unit == GRAVITY_LEN_PX || max_l.unit == GRAVITY_LEN_PERCENT ||
                                 max_l.unit == GRAVITY_LEN_CALC)
                              : (max_l.unit == GRAVITY_LEN_PX ||
                                 (max_l.unit == GRAVITY_LEN_CALC && std::fabs(max_l.percent) <= kEps))) {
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
        const GravityCssOverflow main_ov_base = is_row ? b.style.overflow_x : b.style.overflow_y;
        const GravityCssOverflow main_ov_ext = (ex != nullptr) ? (is_row ? ex->overflow_x : ex->overflow_y)
                                                               : GRAVITY_OVERFLOW_VISIBLE;
        const bool is_nonscroll = ov_nonscroll(main_ov_base) && ov_nonscroll(main_ov_ext);

        const bool is_legacy_webkit_box =
            gravity_css_display_is_legacy_webkit_box(styles, cbox.dom_node);
        const bool is_fieldset_item =
            (tree->document != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
             gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_FIELDSET);
        /* WHATWG Compatibility §3.3 / CSS Flexbox §4.5: flex items in legacy `-webkit-box` /
         * `-webkit-inline-box` containers do not apply automatic minimum sizing (`min-size: auto`),
         * except non-compressible `<fieldset>` elements (HTML Rendering §15.3.10). */
        const bool suppress_auto_min = is_legacy_webkit_box && !is_fieldset_item;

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
        } else if (!has_explicit_min && is_nonscroll && !suppress_auto_min) {
            const bool non_comp_input =
                (tree->document != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
                 gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_INPUT &&
                 !is_compressible_input_control(tree->document, b.dom_node));
            const IntrinsicSizes content_intr =
                (is_row && (b.style.width.unit == GRAVITY_LEN_PX || non_comp_input))
                    ? compute_intrinsic_sizes(tree, ch, opts, true)
                    : intr;
            float content_sugg =
                is_row ? (row_stretched_pct_cross
                              ? measure_row_stretched_cross_w(
                                    GravityCssLength{GRAVITY_LEN_MIN_CONTENT, 0.0F, 0.0F})
                              : std::max(0.0F, content_intr.min_content_width - it.content_main_chrome))
                       : std::max(0.0F, measured_col_auto_h);
            if (item_ratio > 0.0F) {
                const GravityCssLength cross_min_l = is_row ? b.style.min_height : b.style.min_width;
                const GravityCssLength cross_max_l = is_row ? b.style.max_height : b.style.max_width;
                const GravityCssLength cross_sz_l = is_row ? b.style.height : b.style.width;
                const float cross_basis = is_row ? (has_definite_height ? content_height : 0.0F) : content_width;
                const float cross_intr_h = b.has_intrinsic_hint ? b.intrinsic_hint_h : content_sugg / item_ratio;
                const float cross_intr_w = b.has_intrinsic_hint ? b.intrinsic_hint_w : content_sugg;
                const bool stretch_cross_min =
                    (has_definite_height || !is_row) &&
                    ((cross_sz_l.unit == GRAVITY_LEN_STRETCH) ||
                     (cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                      item_ca == GRAVITY_ALIGN_STRETCH &&
                      (cross_sz_l.unit == GRAVITY_LEN_AUTO || cross_sz_l.unit == GRAVITY_LEN_NONE) &&
                      !it.margin_cross_start_auto && !it.margin_cross_end_auto));
                const float raw_cross_val =
                    stretch_cross_min
                        ? std::max(0.0F, cross_basis - it.outer_cross_chrome)
                        : ((cross_sz_l.unit == GRAVITY_LEN_PX ||
                            ((cross_sz_l.unit == GRAVITY_LEN_PERCENT || cross_sz_l.unit == GRAVITY_LEN_CALC) &&
                             cross_basis > 0.0F))
                               ? resolve_box_prop_px(tree, ch, is_row ? "height" : "width", cross_sz_l,
                                                     cross_basis, 0.0F)
                               : (is_row ? cross_intr_h : cross_intr_w));
                const float raw_cross =
                    (!stretch_cross_min &&
                     (cross_sz_l.unit == GRAVITY_LEN_PX ||
                      ((cross_sz_l.unit == GRAVITY_LEN_PERCENT || cross_sz_l.unit == GRAVITY_LEN_CALC) &&
                       cross_basis > 0.0F)) &&
                     b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                        ? std::max(0.0F, raw_cross_val - it.content_cross_chrome)
                        : raw_cross_val;
                float cmin = 0.0F;
                if (cross_min_l.unit == GRAVITY_LEN_PX ||
                    ((cross_min_l.unit == GRAVITY_LEN_PERCENT || cross_min_l.unit == GRAVITY_LEN_CALC) &&
                     cross_basis > 0.0F)) {
                    cmin = resolve_box_prop_px(tree, ch, is_row ? "min-height" : "min-width",
                                               cross_min_l, cross_basis, 0.0F);
                    if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                        cmin = std::max(0.0F, cmin - it.content_cross_chrome);
                    }
                }
                float cmax = kInfinitySize;
                if (cross_max_l.unit == GRAVITY_LEN_PX ||
                    ((cross_max_l.unit == GRAVITY_LEN_PERCENT || cross_max_l.unit == GRAVITY_LEN_CALC) &&
                     cross_basis > 0.0F)) {
                    cmax = resolve_box_prop_px(tree, ch, is_row ? "max-height" : "max-width",
                                               cross_max_l, cross_basis, kInfinitySize);
                    if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                        cmax = std::max(0.0F, cmax - it.content_cross_chrome);
                    }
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
            const bool main_has_pct =
                (main_sz_l.unit == GRAVITY_LEN_PERCENT ||
                 (main_sz_l.unit == GRAVITY_LEN_CALC && std::fabs(main_sz_l.percent) > kEps));
            const bool compress_pct_main =
                main_has_pct && is_compressible_input_control(tree->document, b.dom_node);
            if (main_sz_l.unit == GRAVITY_LEN_PX ||
                (main_sz_l.unit == GRAVITY_LEN_CALC && !main_has_pct) ||
                (main_has_pct && (compress_pct_main || (has_definite_main && avail_main > 0.0F)))) {
                const float spec_basis = compress_pct_main ? 0.0F : avail_main;
                float spec_m = resolve_box_prop_px(tree, ch, is_row ? "width" : "height", main_sz_l,
                                                   spec_basis, content_sugg);
                if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    spec_m = std::max(0.0F, spec_m - it.content_main_chrome);
                }
                content_sugg = std::min(content_sugg, spec_m);
            }
            it.min_main = std::min(content_sugg, it.max_main);
            const GravityCssLength cont_main_l = is_row ? cbox.style.width : cbox.style.height;
            const bool cont_is_intr_main =
                (cont_main_l.unit == GRAVITY_LEN_MIN_CONTENT ||
                 cont_main_l.unit == GRAVITY_LEN_MAX_CONTENT);
            if (cont_is_intr_main && it.grow == 0.0F && has_explicit_basis &&
                !basis_is_pct_indef && basis_len.unit == GRAVITY_LEN_PX) {
                it.min_main = std::min(it.min_main, it.base_main);
            }
        } else {
            it.min_main = 0.0F;
        }
        if (b.kind == GRAVITY_BOX_TABLE) {
            const float tbl_min_c = std::max(0.0F, intr.min_content_width - it.content_main_chrome);
            it.min_main = std::max(it.min_main, tbl_min_c);
        }
        it.measured_col_auto_h = measured_col_auto_h;
        items.push_back(it);
    }

    float orth_inline_h = 0.0F;
    if (!is_row && orth_vert_cont && !has_definite_height && !parent_flex_or_grid &&
        !cbox.is_stretched_grid_item && !items.empty() && raw_is_row &&
        (cbox.style.column_gap.unit == GRAVITY_LEN_PERCENT ||
         cbox.style.column_gap.unit == GRAVITY_LEN_CALC)) {
        float sum_il = 0.0F;
        for (const FlexItem& it : items) {
            const float eff_b = std::clamp(it.base_main, it.min_main, std::max(it.min_main, it.max_main));
            sum_il += eff_b + it.outer_main_chrome;
        }
        const float vp_h = (opts.viewport_height_px > 0.0F)
                               ? opts.viewport_height_px
                               : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        orth_inline_h = std::max(cont_min_h_bound, std::min({sum_il, wrap_max_main, vp_h}));
        if (orth_inline_h > 0.0F) {
            main_gap = resolve_box_prop_px(tree, container, "column-gap", cbox.style.column_gap,
                                           orth_inline_h, 0.0F);
            avail_main = orth_inline_h;
            wrap_limit_main = has_wrap_max_main ? std::min(avail_main, wrap_max_main) : avail_main;
            has_definite_main = true;
            has_wrap_limit = (wrap_limit_main > 0.0F);
        }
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
                    const float raw_item_main =
                        items[i].is_collapsed ? 0.0F : (hypo_i + items[i].outer_main_chrome);
                    const float item_main = is_bal_wrap ? std::max(0.0F, raw_item_main) : raw_item_main;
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
                        std::vector<double> pref_fit_w(active_m + 1U, 0.0);
                        for (size_t i = 0U; i < active_m; ++i) {
                            const FlexItem& fi = items[active_indices[i]];
                            const float eff_max_i = std::max(fi.min_main, fi.max_main);
                            const float hypo_i = std::clamp(fi.base_main, fi.min_main, eff_max_i);
                            const double raw_outer = static_cast<double>(hypo_i + fi.outer_main_chrome);
                            pref_w[i + 1U] = pref_w[i] + raw_outer;
                            pref_fit_w[i + 1U] = pref_fit_w[i] + std::max(0.0, raw_outer);
                        }
                        auto span_len = [&](const std::vector<double>& p, size_t s, size_t e) noexcept -> double {
                            const size_t cnt = e - s;
                            return (p[e] - p[s]) +
                                   static_cast<double>(main_gap) * static_cast<double>(cnt > 1U ? cnt - 1U : 0U);
                        };
                        const size_t stride = active_m + 1U;
                        const double inf_cost = std::numeric_limits<double>::infinity();
                        static constexpr double kBalanceTieEps = 1.0e-3;
                        std::vector<double> dp((target_lines + 1U) * stride, inf_cost);
                        std::vector<size_t> next_brk((target_lines + 1U) * stride, active_m);
                        for (size_t i = 0U; i < active_m; ++i) {
                            const double lw = span_len(pref_w, i, active_m);
                            const double flw = span_len(pref_fit_w, i, active_m);
                            const bool valid = (active_m - i == 1U) || !has_wrap_limit ||
                                               (flw <= static_cast<double>(wrap_limit_main) + static_cast<double>(kEps));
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
                                    const double lw = span_len(pref_w, i, j);
                                    const double flw = span_len(pref_fit_w, i, j);
                                    const bool single = (j - i == 1U);
                                    if (has_wrap_limit && !single &&
                                        flw > static_cast<double>(wrap_limit_main) + static_cast<double>(kEps)) {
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
            bool min_h_expanded = false;
            bool max_h_clamped = false;
            float resolve_avail = has_definite_main ? avail_main : wrap_limit_main;
            if (!is_row && !has_definite_main && (cont_min_h_bound > 0.0F || has_wrap_max_main)) {
                /* CSS Flexbox 1 §9.7: an indefinite-main-size container clamps to [min-height, max-height]
                   only when hypothetical content size underflows min-height or overflows max-height;
                   it must not stretch flex-grow items up to max-height when content fits naturally. */
                float hypo_sum = main_gap * static_cast<float>(active_cnt > 1U ? active_cnt - 1U : 0U);
                for (size_t i = 0U; i < ln.count; ++i) {
                    const FlexItem& hi = items[ln.start_idx + i];
                    if (hi.is_collapsed) continue;
                    const float emx = std::max(hi.min_main, hi.max_main);
                    hypo_sum += std::clamp(hi.base_main, hi.min_main, emx) + hi.outer_main_chrome;
                }
                if (cont_min_h_bound > 0.0F && lines.size() == 1U && cont_min_h_bound > hypo_sum + kEps) {
                    min_h_expanded = true;
                    resolve_avail = has_wrap_max_main ? std::min(cont_min_h_bound, wrap_limit_main)
                                                      : cont_min_h_bound;
                } else if (has_wrap_max_main &&
                           (hypo_sum > wrap_limit_main + kEps || lines.size() > 1U)) {
                    max_h_clamped = true;
                    resolve_avail = wrap_limit_main;
                }
            }
            const float line_avail_main =
                std::max(0.0F, resolve_avail - main_gap * static_cast<float>(active_cnt > 1U ? active_cnt - 1U : 0U));
            resolve_flex_line_lengths(items, ln.start_idx, ln.count, line_avail_main,
                                      has_definite_main || max_h_clamped || min_h_expanded);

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
                const bool saved_w_pre = b.oof_width_pre_resolved;
                const bool saved_h_pre = b.oof_height_pre_resolved;
                const bool is_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                const GravityComputedStyleExt* p2_bex = box_ext(tree, it.box);
                const bool p2_is_content_fb = (p2_bex != nullptr && p2_bex->flex_basis_content);
                const bool p2_has_px_fb =
                    (saved_h.unit == GRAVITY_LEN_AUTO || saved_h.unit == GRAVITY_LEN_NONE) &&
                    !p2_is_content_fb &&
                    (b.style.flex_basis.unit == GRAVITY_LEN_PX ||
                     (b.style.flex_basis.unit == GRAVITY_LEN_CALC &&
                      std::fabs(b.style.flex_basis.percent) <= kEps));
                const bool p2_min_h_orth_def =
                    min_h_expanded &&
                    (cont_is_vert || (p2_bex != nullptr && is_vertical_writing_mode(p2_bex->writing_mode)));
                const bool p2_def_col_main = (has_definite_main || p2_min_h_orth_def);
                const bool is_def_col_h =
                    (!is_row &&
                     ((!p2_is_content_fb && (p2_def_col_main || saved_h.unit == GRAVITY_LEN_PX || p2_has_px_fb)) ||
                      (p2_is_content_fb && p2_def_col_main)));
                const bool is_indef_max_col_h =
                    (!is_row && !is_def_col_h && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                     (max_h_clamped || p2_is_content_fb || min_h_expanded));
                if (is_row) {
                    b.style.width = GravityCssLength{
                        GRAVITY_LEN_PX, is_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                    b.oof_width_pre_resolved = true;
                } else if (is_def_col_h) {
                    b.style.height = GravityCssLength{
                        GRAVITY_LEN_PX, is_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                    b.oof_height_pre_resolved = true;
                } else if (p2_is_content_fb || saved_h.unit == GRAVITY_LEN_PERCENT ||
                           (saved_h.unit == GRAVITY_LEN_CALC && std::fabs(saved_h.percent) > kEps)) {
                    b.style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                }
                const GravityCssAlign pass2_align =
                    b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
                const bool pass2_w_auto =
                    (saved_w.unit == GRAVITY_LEN_AUTO || saved_w.unit == GRAVITY_LEN_NONE);
                const bool pass2_stretch_w =
                    (!is_row && !vert_shrink_cross_w &&
                     ((pass2_w_auto && cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                       pass2_align == GRAVITY_ALIGN_STRETCH &&
                       !it.margin_cross_start_auto && !it.margin_cross_end_auto) ||
                      saved_w.unit == GRAVITY_LEN_STRETCH));
                const GravityComputedStyleExt* p2_ex = box_ext(tree, it.box);
                const bool p2_bal_w =
                    (!is_row && bal_cross_avail >= 0.0F && pass2_w_auto);
                const bool p2_bal_h =
                    (is_row && bal_cross_avail >= 0.0F && p2_ex != nullptr &&
                     is_vertical_writing_mode(p2_ex->writing_mode) &&
                     (saved_h.unit == GRAVITY_LEN_AUTO || saved_h.unit == GRAVITY_LEN_NONE));
                const float p2_cont_w = p2_bal_w ? bal_cross_avail : content_width;
                const float p2_cont_h =
                    is_row ? (p2_bal_h ? bal_cross_avail : (has_definite_height ? content_height : -1.0F))
                           : (has_definite_height ? content_height : -1.0F);
                run_item_box_layout(it.box, it.outer_margin, p2_cont_w, p2_cont_h,
                                    is_row ? true : (p2_bal_w ? false : pass2_stretch_w));
                tree->boxes[it.box].style.width = saved_w;
                tree->boxes[it.box].style.height = saved_h;
                tree->boxes[it.box].oof_width_pre_resolved = saved_w_pre;
                tree->boxes[it.box].oof_height_pre_resolved = saved_h_pre;

                const bool is_cont_col_intr =
                    (!is_row && !has_definite_main &&
                     (cbox.style.height.unit == GRAVITY_LEN_MIN_CONTENT ||
                      cbox.style.height.unit == GRAVITY_LEN_MAX_CONTENT));
                if (is_cont_col_intr) {
                    const BoxRecord& ib_cur = tree->boxes[it.box];
                    const GravityComputedStyleExt* iex_cur = box_ext(tree, it.box);
                    const bool can_g = (it.grow > 0.0F);
                    const bool can_s = (it.shrink > 0.0F);
                    const bool h_fixed =
                        (saved_h.unit == GRAVITY_LEN_PX ||
                         (saved_h.unit == GRAVITY_LEN_CALC && std::fabs(saved_h.percent) <= kEps));
                    float spec_c = -1.0F;
                    if (h_fixed) {
                        spec_c = std::max(0.0F, resolve_length_px(saved_h, 0.0F, 0.0F));
                        if (is_bb) spec_c = std::max(0.0F, spec_c - it.content_main_chrome);
                    }
                    const float unflex_c = it.measured_col_auto_h;
                    float contrib_c = unflex_c;
                    if (spec_c >= 0.0F) contrib_c = std::max(contrib_c, spec_c);
                    if (!can_g) {
                        contrib_c = std::min(contrib_c, it.base_main);
                        if (spec_c >= 0.0F) contrib_c = std::min(contrib_c, spec_c);
                    }
                    if (!can_s) contrib_c = std::max(contrib_c, it.base_main);
                    const bool has_exp_min_h = (iex_cur != nullptr && iex_cur->has_explicit_min_height);
                    if (has_exp_min_h &&
                        (ib_cur.style.min_height.unit == GRAVITY_LEN_PX ||
                         (ib_cur.style.min_height.unit == GRAVITY_LEN_CALC &&
                          std::fabs(ib_cur.style.min_height.percent) <= kEps))) {
                        float mnh = std::max(0.0F, resolve_length_px(ib_cur.style.min_height, 0.0F, 0.0F));
                        if (is_bb) mnh = std::max(0.0F, mnh - it.content_main_chrome);
                        contrib_c = std::max(contrib_c, mnh);
                    }
                    if (ib_cur.style.max_height.unit == GRAVITY_LEN_PX ||
                        (ib_cur.style.max_height.unit == GRAVITY_LEN_CALC &&
                         std::fabs(ib_cur.style.max_height.percent) <= kEps)) {
                        float mxh = std::max(0.0F, resolve_length_px(ib_cur.style.max_height, 0.0F, 0.0F));
                        if (is_bb) mxh = std::max(0.0F, mxh - it.content_main_chrome);
                        contrib_c = std::min(contrib_c, mxh);
                    }
                    contrib_c = std::max(0.0F, contrib_c);
                    it.target_main = contrib_c;
                    tree->boxes[it.box].content_box.height = contrib_c;
                    update_border_box_from_content(tree->boxes[it.box]);
                } else if (is_indef_max_col_h) {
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
            {
                /* CSS Flexbox §9.4: baseline-aligned items expand line cross size to fit ascent+descent */
                float max_over = 0.0F;
                float max_under = 0.0F;
                bool any_first = false;
                float max_last_over = 0.0F;
                float max_last_under = 0.0F;
                bool any_last = false;
                const GravityComputedStyleExt* cont_ext_b = box_ext(tree, container);
                const bool cont_central_b =
                    cont_is_vert && (cont_ext_b == nullptr ||
                                     (cont_ext_b->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                                      cont_ext_b->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                                      cont_ext_b->writing_mode != GRAVITY_WM_SIDEWAYS_RL));
                auto compute_base_item = [&](GravityBoxId item_id, const BoxRecord& fb,
                                             const GravityComputedStyleExt* fex, float item_cross_o,
                                             bool is_last_b, bool& out_over_phys_max) noexcept -> float {
                    out_over_phys_max = is_last_b;
                    if (is_row) {
                        return fb.margin.top + compute_box_baseline_offset(
                                                    tree, item_id, is_last_b, nullptr, cont_central_b, false);
                    }
                    if (fex != nullptr && is_vertical_writing_mode(fex->writing_mode)) {
                        const bool over_left = (fex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                        out_over_phys_max = (is_vertical_rl_order(fex->writing_mode) != is_last_b);
                        const float edge_m = over_left ? fb.margin.left : fb.margin.right;
                        const float from_over =
                            edge_m + compute_vertical_box_baseline_offset(
                                         tree, item_id, is_last_b, !over_left, false, cont_central_b);
                        return over_left ? from_over : (item_cross_o - from_over);
                    }
                    if (cont_central_b) {
                        out_over_phys_max = (base_cross_rev != is_last_b);
                        return fb.margin.left + compute_vertical_box_baseline_offset(
                                                      tree, item_id, is_last_b, false, true, true);
                    }
                    out_over_phys_max = is_last_b;
                    return out_over_phys_max ? (item_cross_o - fb.margin.right) : fb.margin.left;
                };
                for (size_t i = 0U; i < ln.count; ++i) {
                    const FlexItem& it = items[ln.start_idx + i];
                    if (it.is_collapsed || it.margin_cross_start_auto || it.margin_cross_end_auto) {
                        continue;
                    }
                    const BoxRecord& fb = tree->boxes[it.box];
                    const GravityComputedStyleExt* fex = box_ext(tree, it.box);
                    const GravityCssAlign ra =
                        fb.style.has_align_self ? fb.style.align_self : cbox.style.align_items;
                    if (ra != GRAVITY_ALIGN_BASELINE) continue;
                    const uint8_t fl =
                        fb.style.has_align_self ? (fex != nullptr ? fex->align_self_flags : 0U)
                                                : (cont_ext_b != nullptr ? cont_ext_b->align_items_flags : 0U);
                    const bool is_last_b = ((fl & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
                    bool item_over_is_phys_max = is_last_b;
                    const float b_off =
                        compute_base_item(it.box, fb, fex, it.cross_size, is_last_b, item_over_is_phys_max);
                    const bool eff_bl_rev = (!is_row && !is_vertical_writing_mode(cont_wm) &&
                                             cbox.style.direction == GRAVITY_DIRECTION_RTL)
                                                ? phys_cross_rev
                                                : wrap_reverse;
                    const bool group_phys_max = (item_over_is_phys_max != eff_bl_rev);
                    if (group_phys_max) {
                        max_last_over = std::max(max_last_over, b_off);
                        max_last_under = std::max(max_last_under, it.cross_size - b_off);
                        any_last = true;
                    } else {
                        max_over = std::max(max_over, b_off);
                        max_under = std::max(max_under, it.cross_size - b_off);
                        any_first = true;
                    }
                }
                if (any_first) {
                    ln.cross_size = std::max(ln.cross_size, max_over + max_under);
                }
                if (any_last) {
                    ln.cross_size = std::max(ln.cross_size, max_last_over + max_last_under);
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
                const bool sv_w_pre = rb.oof_width_pre_resolved;
                const bool r_bb = (rb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                rb.style.width = GravityCssLength{
                    GRAVITY_LEN_PX, r_bb ? (it.target_main + it.content_main_chrome) : it.target_main, 0.0F};
                rb.oof_width_pre_resolved = true;
                run_item_box_layout(it.box, it.outer_margin, content_width, container_cross, true);
                tree->boxes[it.box].style.width = sv_w;
                tree->boxes[it.box].oof_width_pre_resolved = sv_w_pre;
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
        }
        double cross_start_off_d = 0.0;
        double cross_step_gap_d = static_cast<double>(cross_gap);
        if (!(cbox.style.flex_wrap == GRAVITY_FLEX_NOWRAP && lines.size() == 1U) &&
            !lines.empty() && (definite_cross || container_cross > total_cross)) {
            if (cbox.style.align_content == GRAVITY_ALIGN_STRETCH && container_cross > total_cross) {
                double total_lines_d =
                    static_cast<double>(cross_gap) *
                    static_cast<double>(lines.size() > 1U ? lines.size() - 1U : 0U);
                for (const FlexLine& ln : lines) total_lines_d += static_cast<double>(ln.cross_size);
                double rem_cross_d = static_cast<double>(container_cross) - total_lines_d;
                if (rem_cross_d > 0.0) {
                    const double add_each_d = rem_cross_d / static_cast<double>(lines.size());
                    for (size_t li = 0U; li < lines.size(); ++li) {
                        FlexLine& ln = lines[li];
                        const double old_sz = static_cast<double>(ln.cross_size);
                        const double d = (li + 1U == lines.size()) ? rem_cross_d : add_each_d;
                        ln.cross_size = static_cast<float>(old_sz + d);
                        rem_cross_d -= (static_cast<double>(ln.cross_size) - old_sz);
                    }
                    total_cross = container_cross;
                }
            } else if (std::fabs(container_cross - total_cross) > 0.0F) {
                const GravityComputedStyleExt* cex_ac = box_ext(tree, container);
                const uint8_t ac_flags = cex_ac != nullptr ? cex_ac->align_content_flags : 0U;
                const bool ac_safe = ((ac_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
                const bool ac_logical_se = ((ac_flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U);
                double total_lines_d =
                    static_cast<double>(cross_gap) *
                    static_cast<double>(lines.size() > 1U ? lines.size() - 1U : 0U);
                for (const FlexLine& ln : lines) total_lines_d += static_cast<double>(ln.cross_size);
                const double free_cross_lines = static_cast<double>(container_cross) - total_lines_d;
                const GravityCssAlign eff_ac =
                    ac_logical_se ? mirror_align_for_reverse(cbox.style.align_content, wrap_reverse)
                                  : cbox.style.align_content;
                if (ac_safe && free_cross_lines < 0.0) {
                    cross_start_off_d = wrap_reverse ? free_cross_lines : 0.0;
                    cross_step_gap_d = static_cast<double>(cross_gap);
                } else {
                    compute_just_offsets_d(eff_ac, ac_safe, free_cross_lines, lines.size(),
                                           static_cast<double>(cross_gap), cross_start_off_d,
                                           cross_step_gap_d);
                }
            }
        }
        cross_start_off = static_cast<float>(cross_start_off_d);
        cross_step_gap = static_cast<float>(cross_step_gap_d);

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
        const FlexLine& vf = wrap_reverse ? lines.back() : lines.front();
        const FlexLine& vl = wrap_reverse ? lines.front() : lines.back();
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
    float final_avail_main =
        has_definite_main ? avail_main
                          : std::max(cont_min_h_bound, std::min(max_line_main_used, wrap_max_main));

    float effective_box_w = content_width;
    if (vert_shrink_cross_w) {
        effective_box_w = container_cross;
    } else if (vert_shrink_main_w) {
        effective_box_w = clamp_dimension_box(tree, container, true, max_line_main_used,
                                              cbox.style.min_width, cbox.style.max_width,
                                              content_width, nullptr);
        final_avail_main = effective_box_w;
        tree->boxes[container].content_box.width = effective_box_w;
        update_border_box_from_content(tree->boxes[container]);
    }
    const float cross_span = is_row ? container_cross : effective_box_w;
    const float cross_base = is_row ? cbox.content_box.y : cbox.content_box.x;
    double cur_cross_d = static_cast<double>(cross_start_off);
    const double cross_step_gap_d = static_cast<double>(cross_step_gap);
    for (size_t li = 0U; li < lines.size(); ++li) {
        const FlexLine& ln = lines[li];
        const double line_cross_pos_d =
            phys_cross_rev
                ? (static_cast<double>(cross_base) + static_cast<double>(cross_span) - cur_cross_d -
                   static_cast<double>(ln.cross_size))
                : (static_cast<double>(cross_base) + cur_cross_d);
        const float line_cross_origin = static_cast<float>(line_cross_pos_d);
        size_t active_cnt = 0U;
        for (size_t i = 0U; i < ln.count; ++i) {
            if (!items[ln.start_idx + i].is_collapsed) ++active_cnt;
        }
        double used_main_d =
            static_cast<double>(main_gap) * static_cast<double>(active_cnt > 1U ? active_cnt - 1U : 0U);
        size_t auto_main_margins = 0U;
        for (size_t i = 0U; i < ln.count; ++i) {
            const FlexItem& it = items[ln.start_idx + i];
            if (it.is_collapsed) continue;
            used_main_d += static_cast<double>(it.target_main) + static_cast<double>(it.outer_main_chrome);
            if (it.margin_main_start_auto) ++auto_main_margins;
            if (it.margin_main_end_auto) ++auto_main_margins;
        }

        const double free_main_d = static_cast<double>(final_avail_main) - used_main_d;
        const double auto_m_share_d =
            (auto_main_margins > 0U && free_main_d > 0.0)
                ? (free_main_d / static_cast<double>(auto_main_margins))
                : 0.0;
        const float auto_m_share = static_cast<float>(auto_m_share_d);

        double main_off_d = 0.0;
        double step_gap_d = static_cast<double>(main_gap);
        const GravityComputedStyleExt* cont_ext = box_ext(tree, container);
        const uint8_t just_flags = cont_ext != nullptr ? cont_ext->justify_content_flags : 0U;
        const bool just_safe = ((just_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
        const bool just_phys_lr = ((just_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U);
        const bool just_logical_se = ((just_flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U);
        if (auto_main_margins == 0U) {
            GravityCssAlign eff_just = cbox.style.justify_content;
            if (eff_just == GRAVITY_ALIGN_STRETCH || ((just_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U) ||
                (eff_just == GRAVITY_ALIGN_SPACE_BETWEEN && active_cnt <= 1U)) {
                eff_just = GRAVITY_ALIGN_FLEX_START;
            }
            if (just_phys_lr) {
                /* CSS Box Alignment 3 §5.1.1: left/right parallel inline/horizontal use physical side; else start. */
                if (!is_row && !cont_is_vert) eff_just = mirror_align_for_reverse(GRAVITY_ALIGN_FLEX_START, base_main_rev);
            } else if (just_logical_se) {
                eff_just = mirror_align_for_reverse(eff_just, base_main_rev);
            } else {
                eff_just = mirror_align_for_reverse(eff_just, phys_main_rev);
            }
            if (just_safe && free_main_d < 0.0) {
                main_off_d = base_main_rev ? free_main_d : 0.0;
                step_gap_d = static_cast<double>(main_gap);
            } else {
                compute_just_offsets_d(eff_just, just_safe, free_main_d, active_cnt,
                                       static_cast<double>(main_gap), main_off_d, step_gap_d);
            }
        }

        const bool cont_central_p =
            cont_is_vert && (cont_ext == nullptr ||
                             (cont_ext->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                              cont_ext->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                              cont_ext->writing_mode != GRAVITY_WM_SIDEWAYS_RL));
        auto item_cross_baseline_from_min = [&](GravityBoxId item_id, const BoxRecord& b,
                                                float item_cross_outer, bool use_last,
                                                bool& out_over_phys_max) noexcept -> float {
            out_over_phys_max = use_last;
            if (is_row) {
                return b.margin.top + compute_box_baseline_offset(
                                          tree, item_id, use_last, nullptr, cont_central_p, false);
            }
            const GravityComputedStyleExt* iex = box_ext(tree, item_id);
            if (iex != nullptr && is_vertical_writing_mode(iex->writing_mode)) {
                const bool over_left = (iex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                out_over_phys_max = (is_vertical_rl_order(iex->writing_mode) != use_last);
                const float edge_m = over_left ? b.margin.left : b.margin.right;
                const float from_over =
                    edge_m + compute_vertical_box_baseline_offset(
                                 tree, item_id, use_last, !over_left, false, cont_central_p);
                return over_left ? from_over : (item_cross_outer - from_over);
            }
            if (cont_central_p) {
                out_over_phys_max = (base_cross_rev != use_last);
                return b.margin.left + compute_vertical_box_baseline_offset(
                                           tree, item_id, use_last, false, true, true);
            }
            out_over_phys_max = use_last;
            return out_over_phys_max ? (item_cross_outer - b.margin.right) : b.margin.left;
        };
        float line_max_base_dist = 0.0F;
        float line_max_last_dist_end = 0.0F;
        for (size_t k = 0U; k < ln.count; ++k) {
            const FlexItem& it = items[ln.start_idx + k];
            if (it.is_collapsed || it.margin_cross_start_auto || it.margin_cross_end_auto) continue;
            const BoxRecord& b = tree->boxes[it.box];
            const GravityComputedStyleExt* iex = box_ext(tree, it.box);
            const GravityCssAlign raw_align =
                b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
            if (raw_align != GRAVITY_ALIGN_BASELINE) continue;
            const uint8_t fl =
                b.style.has_align_self ? (iex != nullptr ? iex->align_self_flags : 0U)
                                       : (cont_ext != nullptr ? cont_ext->align_items_flags : 0U);
            const bool is_last_b = ((fl & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
            const float item_cross = is_row ? (b.border_box.height + b.margin.top + b.margin.bottom)
                                            : (b.border_box.width + b.margin.left + b.margin.right);
            bool item_over_is_phys_max = is_last_b;
            const float b_from_min =
                item_cross_baseline_from_min(it.box, b, item_cross, is_last_b, item_over_is_phys_max);
            const bool eff_bl_rev = (!is_row && !is_vertical_writing_mode(cont_wm) &&
                                     cbox.style.direction == GRAVITY_DIRECTION_RTL)
                                        ? phys_cross_rev
                                        : wrap_reverse;
            const bool group_phys_max = (item_over_is_phys_max != eff_bl_rev);
            if (group_phys_max) {
                const float dist_from_max = item_cross - b_from_min;
                line_max_last_dist_end = std::max(line_max_last_dist_end, dist_from_max);
            } else {
                line_max_base_dist = std::max(line_max_base_dist, b_from_min);
            }
        }

        double cur_main_d =
            static_cast<double>(is_row ? cbox.content_box.x : cbox.content_box.y) + main_off_d;
        size_t active_seen = 0U;
        for (size_t k = 0U; k < ln.count; ++k) {
            const size_t idx = phys_main_rev ? (ln.start_idx + ln.count - 1U - k) : (ln.start_idx + k);
            const FlexItem& it = items[idx];
            BoxRecord& b = tree->boxes[it.box];
            if (it.is_collapsed) {
                const float cm = static_cast<float>(cur_main_d);
                const float c_x = is_row ? cm : line_cross_origin;
                const float c_y = is_row ? line_cross_origin : cm;
                shift_box_subtree(tree, it.box, c_x - b.border_box.x, c_y - b.border_box.y);
                continue;
            }
            if (active_seen > 0U) cur_main_d += step_gap_d;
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
            const bool expl_cross_stretch =
                (is_row && b.style.height.unit == GRAVITY_LEN_STRETCH) ||
                (!is_row && b.style.width.unit == GRAVITY_LEN_STRETCH);
            const GravityCssAlign align =
                (expl_cross_stretch ||
                 (raw_cross_align == GRAVITY_ALIGN_STRETCH &&
                  !it.margin_cross_start_auto && !it.margin_cross_end_auto &&
                  ((is_row && b.style.height.unit == GRAVITY_LEN_AUTO) ||
                   (!is_row && b.style.width.unit == GRAVITY_LEN_AUTO))))
                    ? GRAVITY_ALIGN_STRETCH
                    : mirror_align_for_reverse(unmirrored_align, eff_cross_rev);

            if (align == GRAVITY_ALIGN_STRETCH) {
                float raw_stretched = std::max(0.0F, ln.cross_size - it.outer_cross_chrome);
                const bool hit_exact_end_edge =
                    (is_row && !phys_cross_rev && li + 1U == lines.size() && lines.size() > 1U &&
                     cbox.style.align_content == GRAVITY_ALIGN_STRETCH &&
                     it.margin_cross_start_auto == false && it.margin_cross_end_auto == false &&
                     std::fabs(total_cross - container_cross) <= kEps);
                if (hit_exact_end_edge && it.outer_cross_chrome <= kEps && b.margin.top <= kEps &&
                    b.margin.bottom <= kEps) {
                    const double end_y_d =
                        static_cast<double>(cross_base) + static_cast<double>(cross_span);
                    const double exact_h_d = end_y_d - static_cast<double>(line_cross_origin);
                    if (exact_h_d >= 0.0) raw_stretched = static_cast<float>(exact_h_d);
                }
                const float stretch_basis = is_row ? (has_definite_height ? content_height : 0.0F) : content_width;
                const float stretched = clamp_dimension_box(
                    tree, it.box, !is_row, raw_stretched,
                    is_row ? b.style.min_height : b.style.min_width,
                    is_row ? b.style.max_height : b.style.max_width,
                    stretch_basis, nullptr);
                const float prev_c = is_row ? b.content_box.height : b.content_box.width;
                const bool need_relayout =
                    (std::fabs(stretched - prev_c) > kEps) ||
                    (is_row && (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE) &&
                     has_pct_height_subtree(tree, it.box));
                if (need_relayout &&
                    (b.first_child != GRAVITY_BOX_INVALID || b.kind == GRAVITY_BOX_FLEX ||
                     b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_TABLE || b.has_intrinsic_hint)) {
                    const GravityCssLength sv_w = b.style.width;
                    const GravityCssLength sv_h = b.style.height;
                    const GravityCssLength sv_mn_w = b.style.min_width;
                    const GravityCssLength sv_mx_w = b.style.max_width;
                    const GravityCssLength sv_mn_h = b.style.min_height;
                    const GravityCssLength sv_mx_h = b.style.max_height;
                    const bool sv_w_pre = b.oof_width_pre_resolved;
                    const bool sv_h_pre = b.oof_height_pre_resolved;
                    const bool s_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                    const bool stretch_def_col_h =
                        (has_definite_main || sv_h.unit == GRAVITY_LEN_PX);
                    if (is_row) {
                        b.style.width = GravityCssLength{
                            GRAVITY_LEN_PX, s_bb ? (it.target_main + it.content_main_chrome) : it.target_main,
                            0.0F};
                        b.style.height = GravityCssLength{
                            GRAVITY_LEN_PX, s_bb ? (stretched + it.content_cross_chrome) : stretched, 0.0F};
                        b.style.min_height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                        b.style.max_height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                        b.oof_width_pre_resolved = true;
                        b.oof_height_pre_resolved = true;
                        run_item_box_layout(it.box, it.outer_margin, content_width, stretched, true);
                    } else {
                        b.style.width = GravityCssLength{
                            GRAVITY_LEN_PX, s_bb ? (stretched + it.content_cross_chrome) : stretched, 0.0F};
                        b.style.min_width = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                        b.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                        b.oof_width_pre_resolved = true;
                        if (stretch_def_col_h) {
                            b.style.height = GravityCssLength{
                                GRAVITY_LEN_PX, s_bb ? (it.target_main + it.content_main_chrome) : it.target_main,
                                0.0F};
                            b.oof_height_pre_resolved = true;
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
                    tree->boxes[it.box].style.min_width = sv_mn_w;
                    tree->boxes[it.box].style.max_width = sv_mx_w;
                    tree->boxes[it.box].style.min_height = sv_mn_h;
                    tree->boxes[it.box].style.max_height = sv_mx_h;
                    tree->boxes[it.box].oof_width_pre_resolved = sv_w_pre;
                    tree->boxes[it.box].oof_height_pre_resolved = sv_h_pre;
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
                    const bool is_last_b = ((cross_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
                    bool item_over_is_phys_max = is_last_b;
                    const float b_from_min = item_cross_baseline_from_min(
                        it.box, b, item_cross, is_last_b, item_over_is_phys_max);
                    const bool eff_bl_rev = (!is_row && !is_vertical_writing_mode(cont_wm) &&
                                             cbox.style.direction == GRAVITY_DIRECTION_RTL)
                                                ? phys_cross_rev
                                                : wrap_reverse;
                    const bool group_phys_max = (item_over_is_phys_max != eff_bl_rev);
                    if (group_phys_max) {
                        const float dist_from_max = item_cross - b_from_min;
                        const float shift_from_max = line_max_last_dist_end - dist_from_max;
                        cross_off = free_cross - shift_from_max;
                    } else {
                        cross_off = line_max_base_dist - b_from_min;
                    }
                }
            }

            const double cur_main_end_start =
                cur_main_d + (it.margin_main_start_auto ? auto_m_share_d : 0.0);
            const float dst_bx =
                is_row ? static_cast<float>(cur_main_end_start +
                                            static_cast<double>(it.margin_main_start_auto ? 0.0F : b.margin.left))
                       : (line_cross_origin + cross_off + b.margin.left);
            const float dst_by =
                is_row ? (line_cross_origin + cross_off + b.margin.top)
                       : static_cast<float>(cur_main_end_start +
                                            static_cast<double>(it.margin_main_start_auto ? 0.0F : b.margin.top));
            shift_box_subtree(tree, it.box, dst_bx - b.border_box.x, dst_by - b.border_box.y);

            const double extra_m_d = (it.margin_main_start_auto ? auto_m_share_d : 0.0) +
                                     (it.margin_main_end_auto ? auto_m_share_d : 0.0);
            cur_main_d +=
                static_cast<double>(it.target_main) + static_cast<double>(it.outer_main_chrome) + extra_m_d;
        }
        cur_cross_d += static_cast<double>(ln.cross_size) + cross_step_gap_d;
    }

    if (flex_y_contained && !orig_flex_def_h) {
        out_used_height = flex_contained_h;
    } else if (is_row) {
        out_used_height = container_cross;
    } else {
        out_used_height = (orth_inline_h > 0.0F) ? orth_inline_h : max_line_main_used;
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
        float max_right = cbox.content_box.x + content_width;
        float max_bottom = cbox.content_box.y + out_used_height;
        for (const FlexItem& it : items) {
            if (it.is_collapsed) continue;
            const BoxRecord& ib = tree->boxes[it.box];
            max_right = std::max(max_right, ib.border_box.x + ib.border_box.width + ib.margin.right);
            max_bottom = std::max(max_bottom, ib.border_box.y + ib.border_box.height + ib.margin.bottom);
        }
        tree->boxes[container].scroll_width = std::max(content_width, max_right - cbox.content_box.x);
        tree->boxes[container].scroll_height = std::max(out_used_height, max_bottom - cbox.content_box.y);
        apply_transformed_scrollable_overflow(tree, container, content_width,
                                              has_definite_height ? content_height : out_used_height, true);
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
                           float& out_used_height,
                           float indef_min_height) {
    const BoxRecord cbox = tree->boxes[container];
    const GravityComputedStyleExt* cex = box_ext(tree, container);

    /* CSS Contain 2 §3.1 & CSS Sizing 4 §4.1: size containment sizes a grid container as if
     * it had no contents (or using contain-intrinsic-size), providing a definite block size
     * for track sizing (fr / repeat(auto-fit)) while still laying out grid items normally. */
    const bool grid_vert_c = (cex != nullptr && is_vertical_writing_mode(cex->writing_mode));
    const bool grid_size_c = (cex != nullptr && (cex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U);
    const bool grid_inline_c =
        (cex != nullptr &&
         (cex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U);
    const bool grid_y_contained = (!grid_vert_c && grid_size_c) || (grid_vert_c && grid_inline_c);
    const bool orig_grid_def_h = has_definite_height;
    float grid_contained_h = 0.0F;
    if (grid_y_contained && !has_definite_height) {
        const float raw_ci_h =
            (cex->contain_intrinsic_height.unit == GRAVITY_LEN_PX)
                ? cex->contain_intrinsic_height.value
                : 0.0F;
        grid_contained_h = clamp_dimension_box(tree, container, false, raw_ci_h,
                                               cbox.style.min_height, cbox.style.max_height,
                                               0.0F, nullptr);
        content_height = grid_contained_h;
        has_definite_height = true;
    }

    GridModel model;
    build_grid_model(tree, styles, container, content_width, content_height, opts,
                     true, model, indef_min_height);
    const size_t num_cols = model.cols.size();
    const size_t num_rows = model.rows.size();
    if (model.placed.empty() && model.oof_children.empty() && num_rows == 0U && num_cols == 0U) {
        out_used_height = (grid_y_contained && !orig_grid_def_h) ? grid_contained_h : 0.0F;
        return;
    }

    const bool gl_col_stack =
        (cex != nullptr && cex->is_grid_lanes && cex->grid_rows_masonry && num_cols > 0U);
    const bool gl_row_stack =
        (cex != nullptr && cex->is_grid_lanes && cex->grid_cols_masonry && num_rows > 0U);
    if (!gl_col_stack && !gl_row_stack && cex != nullptr &&
        (cex->grid_rows_masonry || cex->grid_cols_masonry)) {
        /* CSS Grid Level 3: Waterfall Masonry Track Placement with auto-fit collapsing */
        if (cex->grid_rows_masonry && num_cols > 0U) {
            std::vector<float> cw_vec(num_cols, 0.0F);
            auto solve_masonry_col_widths = [&](const std::vector<bool>* col_has_opt,
                                                const std::vector<size_t>* placed_cols_opt,
                                                std::vector<float>& out_cx) {
                size_t m_active_c = 0U;
                float m_fixed_w = 0.0F;
                float m_tot_fr = 0.0F;
                cw_vec.assign(num_cols, 0.0F);
                for (size_t c = 0U; c < num_cols; ++c) {
                    const bool in_af =
                        model.col_auto_fit && c >= model.col_auto_repeat_start && c < model.col_auto_repeat_end;
                    if (in_af && col_has_opt != nullptr && !(*col_has_opt)[c]) {
                        cw_vec[c] = 0.0F;
                        continue;
                    }
                    ++m_active_c;
                    const GridTrackSpec& tr = model.cols[c];
                    const float fw = track_fr(tr);
                    if (fw > 0.0F) {
                        m_tot_fr += fw;
                    } else {
                        float wpx = eval_track_min_px(tr, content_width, 0.0F, 0.0F);
                        if (wpx <= 0.0F) {
                            for (size_t pi = 0U; pi < model.placed.size(); ++pi) {
                                const GridPlacedItem& gi = model.placed[pi];
                                const size_t item_c =
                                    (placed_cols_opt != nullptr) ? (*placed_cols_opt)[pi] : gi.col;
                                if (item_c == c && gi.col_span == 1U) {
                                    wpx = std::max(wpx, gi.intr.max_content_width);
                                }
                            }
                        }
                        if (tr.is_minmax && (tr.max_len.unit == GRAVITY_LEN_PX ||
                                             tr.max_len.unit == GRAVITY_LEN_PERCENT ||
                                             tr.max_len.unit == GRAVITY_LEN_CALC)) {
                            const float mxpx = resolve_length_px(tr.max_len, content_width, 0.0F);
                            if (mxpx > wpx) wpx = mxpx;
                        }
                        cw_vec[c] = wpx;
                        m_fixed_w += wpx;
                    }
                }
                m_fixed_w += model.col_gap * static_cast<float>(m_active_c > 1U ? m_active_c - 1U : 0U);
                const float fr_px =
                    m_tot_fr > kEps ? (std::max(0.0F, content_width - m_fixed_w) / m_tot_fr) : 0.0F;
                for (size_t c = 0U; c < num_cols; ++c) {
                    const bool in_af =
                        model.col_auto_fit && c >= model.col_auto_repeat_start && c < model.col_auto_repeat_end;
                    if (in_af && col_has_opt != nullptr && !(*col_has_opt)[c]) continue;
                    const float fw = track_fr(model.cols[c]);
                    if (fw > 0.0F) cw_vec[c] = fw * fr_px;
                }
                if (col_has_opt != nullptr && m_tot_fr <= kEps && content_width > m_fixed_w + kEps &&
                    (cbox.style.justify_content == GRAVITY_ALIGN_STRETCH ||
                     (cex != nullptr && (cex->justify_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U))) {
                    size_t str_cnt = 0U;
                    for (size_t c = 0U; c < num_cols; ++c) {
                        const bool in_af = model.col_auto_fit && c >= model.col_auto_repeat_start &&
                                           c < model.col_auto_repeat_end;
                        if (in_af && !(*col_has_opt)[c]) continue;
                        if (track_fr(model.cols[c]) <= 0.0F &&
                            effective_max_len(model.cols[c]).unit == GRAVITY_LEN_AUTO) {
                            ++str_cnt;
                        }
                    }
                    if (str_cnt > 0U) {
                        double rem_d = static_cast<double>(content_width) - static_cast<double>(m_fixed_w);
                        const double add_d = rem_d / static_cast<double>(str_cnt);
                        size_t rem_c = str_cnt;
                        for (size_t c = 0U; c < num_cols; ++c) {
                            const bool in_af = model.col_auto_fit && c >= model.col_auto_repeat_start &&
                                               c < model.col_auto_repeat_end;
                            if (in_af && !(*col_has_opt)[c]) continue;
                            if (track_fr(model.cols[c]) <= 0.0F &&
                                effective_max_len(model.cols[c]).unit == GRAVITY_LEN_AUTO) {
                                const double old_w = static_cast<double>(cw_vec[c]);
                                const double d = (rem_c == 1U) ? rem_d : add_d;
                                cw_vec[c] = static_cast<float>(old_w + d);
                                rem_d -= (static_cast<double>(cw_vec[c]) - old_w);
                                --rem_c;
                            }
                        }
                    }
                }
                out_cx.assign(num_cols, cbox.content_box.x);
                for (size_t c = 1U; c < num_cols; ++c) {
                    const bool prev_af = model.col_auto_fit && col_has_opt != nullptr &&
                                         (c - 1U) >= model.col_auto_repeat_start &&
                                         (c - 1U) < model.col_auto_repeat_end && !(*col_has_opt)[c - 1U];
                    out_cx[c] = out_cx[c - 1U] + cw_vec[c - 1U] + (prev_af ? 0.0F : model.col_gap);
                }
            };
            std::vector<float> cx_vec;
            solve_masonry_col_widths(nullptr, nullptr, cx_vec);

            std::vector<bool> m_col_has(num_cols, false);
            std::vector<size_t> placed_cols(model.placed.size(), 0U);
            {
                std::vector<float> probe_cursor_y(num_cols, cbox.content_box.y);
                for (size_t pi = 0U; pi < model.placed.size(); ++pi) {
                    const GridPlacedItem& gi = model.placed[pi];
                    const size_t sp = std::min(gi.col_span, num_cols);
                    size_t best_c = std::min(gi.col, num_cols - sp);
                    if (tree->boxes[gi.box].style.grid_col_start == 0 &&
                        tree->boxes[gi.box].style.grid_col_end == 0) {
                        float best_y = kInfinitySize;
                        for (size_t c = 0U; c + sp <= num_cols; ++c) {
                            float mx = 0.0F;
                            for (size_t k = 0U; k < sp; ++k) mx = std::max(mx, probe_cursor_y[c + k]);
                            if (mx < best_y - kEps) {
                                best_y = mx;
                                best_c = c;
                            }
                        }
                    }
                    placed_cols[pi] = best_c;
                    for (size_t k = 0U; k < sp; ++k) {
                        m_col_has[best_c + k] = true;
                        probe_cursor_y[best_c + k] +=
                            std::max(1.0F, gi.intr.max_content_width > 0.0F ? 1.0F : 1.0F);
                    }
                }
            }
            if (model.col_auto_fit) {
                solve_masonry_col_widths(&m_col_has, &placed_cols, cx_vec);
            }

            std::vector<float> col_cursor_y(num_cols, cbox.content_box.y);
            for (size_t pi = 0U; pi < model.placed.size(); ++pi) {
                const GridPlacedItem& gi = model.placed[pi];
                const size_t sp = std::min(gi.col_span, num_cols);
                const size_t best_c = placed_cols[pi];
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
            if (model.explicit_col_count > 0U || !model.placed.empty()) {
                tree->boxes[container].resolved_grid_cols = cw_vec;
            }
            return;
        }
        if (cex->grid_cols_masonry && num_rows > 0U) {
            const float eff_rh = has_definite_height
                                     ? content_height
                                     : (indef_min_height > 0.0F
                                            ? indef_min_height
                                            : (opts.viewport_height_px > 0.0F
                                                   ? opts.viewport_height_px
                                                   : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT)));
            std::vector<float> rh_vec(num_rows, 0.0F);
            size_t m_active_r = 0U;
            auto solve_masonry_row_heights = [&](const std::vector<bool>* row_has_opt,
                                                 std::vector<float>& out_ry) {
                m_active_r = 0U;
                float fixed_h = 0.0F;
                float tot_fr = 0.0F;
                rh_vec.assign(num_rows, 0.0F);
                for (size_t r = 0U; r < num_rows; ++r) {
                    const bool in_af =
                        model.row_auto_fit && r >= model.row_auto_repeat_start && r < model.row_auto_repeat_end;
                    if (in_af && row_has_opt != nullptr && !(*row_has_opt)[r]) {
                        rh_vec[r] = 0.0F;
                        continue;
                    }
                    ++m_active_r;
                    const float fw = track_fr(model.rows[r]);
                    if (fw > 0.0F) {
                        tot_fr += fw;
                    } else {
                        float hpx = eval_track_min_px(model.rows[r], eff_rh, 0.0F, 0.0F);
                        const GridTrackSpec& rtr = model.rows[r];
                        if (rtr.is_minmax && (rtr.max_len.unit == GRAVITY_LEN_PX ||
                                              (has_definite_height &&
                                               (rtr.max_len.unit == GRAVITY_LEN_PERCENT ||
                                                rtr.max_len.unit == GRAVITY_LEN_CALC)))) {
                            const float mxpx = resolve_length_px(rtr.max_len, eff_rh, 0.0F);
                            if (mxpx > hpx) hpx = mxpx;
                        }
                        rh_vec[r] = hpx;
                        fixed_h += hpx;
                    }
                }
                fixed_h += model.row_gap * static_cast<float>(m_active_r > 1U ? m_active_r - 1U : 0U);
                const float fr_px = tot_fr > kEps ? (std::max(0.0F, eff_rh - fixed_h) / tot_fr) : 0.0F;
                for (size_t r = 0U; r < num_rows; ++r) {
                    const bool in_af =
                        model.row_auto_fit && r >= model.row_auto_repeat_start && r < model.row_auto_repeat_end;
                    if (in_af && row_has_opt != nullptr && !(*row_has_opt)[r]) continue;
                    const float fw = track_fr(model.rows[r]);
                    if (fw > 0.0F) rh_vec[r] = fw * fr_px;
                }
                if (row_has_opt != nullptr && tot_fr <= kEps && has_definite_height &&
                    eff_rh > fixed_h + kEps &&
                    (cbox.style.align_content == GRAVITY_ALIGN_STRETCH ||
                     (cex != nullptr && (cex->align_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U))) {
                    size_t str_cnt = 0U;
                    for (size_t r = 0U; r < num_rows; ++r) {
                        const bool in_af = model.row_auto_fit && r >= model.row_auto_repeat_start &&
                                           r < model.row_auto_repeat_end;
                        if (in_af && !(*row_has_opt)[r]) continue;
                        if (track_fr(model.rows[r]) <= 0.0F &&
                            effective_max_len(model.rows[r]).unit == GRAVITY_LEN_AUTO) {
                            ++str_cnt;
                        }
                    }
                    if (str_cnt > 0U) {
                        double rem_d = static_cast<double>(eff_rh) - static_cast<double>(fixed_h);
                        const double add_d = rem_d / static_cast<double>(str_cnt);
                        size_t rem_r = str_cnt;
                        for (size_t r = 0U; r < num_rows; ++r) {
                            const bool in_af = model.row_auto_fit && r >= model.row_auto_repeat_start &&
                                               r < model.row_auto_repeat_end;
                            if (in_af && !(*row_has_opt)[r]) continue;
                            if (track_fr(model.rows[r]) <= 0.0F &&
                                effective_max_len(model.rows[r]).unit == GRAVITY_LEN_AUTO) {
                                const double old_h = static_cast<double>(rh_vec[r]);
                                const double d = (rem_r == 1U) ? rem_d : add_d;
                                rh_vec[r] = static_cast<float>(old_h + d);
                                rem_d -= (static_cast<double>(rh_vec[r]) - old_h);
                                --rem_r;
                            }
                        }
                    }
                }
                out_ry.assign(num_rows, cbox.content_box.y);
                for (size_t r = 1U; r < num_rows; ++r) {
                    const bool prev_af = model.row_auto_fit && row_has_opt != nullptr &&
                                         (r - 1U) >= model.row_auto_repeat_start &&
                                         (r - 1U) < model.row_auto_repeat_end && !(*row_has_opt)[r - 1U];
                    out_ry[r] = out_ry[r - 1U] + rh_vec[r - 1U] + (prev_af ? 0.0F : model.row_gap);
                }
            };
            std::vector<float> ry_vec;
            solve_masonry_row_heights(nullptr, ry_vec);

            std::vector<bool> m_row_has(num_rows, false);
            std::vector<float> row_cursor_x(num_rows, cbox.content_box.x);
            std::vector<size_t> placed_rows(model.placed.size(), 0U);
            for (size_t pi = 0U; pi < model.placed.size(); ++pi) {
                const GridPlacedItem& gi = model.placed[pi];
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
                placed_rows[pi] = best_r;
                for (size_t k = 0U; k < sp; ++k) m_row_has[best_r + k] = true;
                const float est_w = std::max(1.0F, gi.intr.max_content_width);
                for (size_t k = 0U; k < sp; ++k) row_cursor_x[best_r + k] += est_w + model.col_gap;
            }
            if (model.row_auto_fit) {
                solve_masonry_row_heights(&m_row_has, ry_vec);
            }

            row_cursor_x.assign(num_rows, cbox.content_box.x);
            for (size_t pi = 0U; pi < model.placed.size(); ++pi) {
                const GridPlacedItem& gi = model.placed[pi];
                const size_t sp = std::min(gi.row_span, num_rows);
                const size_t best_r = placed_rows[pi];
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
            double tot_rh_d =
                static_cast<double>(model.row_gap) * static_cast<double>(m_active_r > 1U ? m_active_r - 1U : 0U);
            for (const float hv : rh_vec) tot_rh_d += static_cast<double>(hv);
            out_used_height = static_cast<float>(tot_rh_d);
            if (model.explicit_row_count > 0U || !model.placed.empty()) {
                tree->boxes[container].resolved_grid_rows = rh_vec;
            }
            return;
        }
    }

    const GravityCssWritingMode c_wm = (cex != nullptr) ? cex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool vert_wm = is_vertical_writing_mode(c_wm);
    const bool c_def_w_unit =
        (cbox.style.width.unit == GRAVITY_LEN_PX ||
         cbox.style.width.unit == GRAVITY_LEN_PERCENT ||
         cbox.style.width.unit == GRAVITY_LEN_CALC);
    const bool vert_block_def = vert_wm && (c_def_w_unit || cbox.is_stretched_grid_item);
    const float col_avail =
        vert_wm ? (has_definite_height ? content_height : 0.0F) : content_width;
    float block_avail = vert_wm ? (vert_block_def ? content_width : 0.0F) : content_height;
    const bool has_def_cols = vert_wm ? has_definite_height : true;
    const bool has_def_rows = vert_wm ? vert_block_def : has_definite_height;
    const GravityEdgeSizes c_mrg_root = resolve_edges_px(cbox.style.margin, content_width);
    (void)c_mrg_root;

    /* CSS Grid Lanes L3 §4.1: Auto-placed items occupy grid-axis tracks sequentially
     * starting from 0 (independently of explicitly placed items) before auto-fit collapsing. */
    if (gl_col_stack) {
        size_t gl_cur_c = 0U;
        for (GridPlacedItem& gi : model.placed) {
            if (!gi.has_explicit_col) {
                const size_t sp = std::min(std::max<size_t>(1U, gi.col_span), num_cols);
                if (gl_cur_c + sp > num_cols) gl_cur_c = 0U;
                gi.col = gl_cur_c;
                gi.col_span = sp;
                gl_cur_c = (gl_cur_c + sp < num_cols) ? (gl_cur_c + sp) : 0U;
            }
        }
    } else if (gl_row_stack) {
        size_t gl_cur_r = 0U;
        for (GridPlacedItem& gi : model.placed) {
            if (!gi.has_explicit_row) {
                const size_t sp = std::min(std::max<size_t>(1U, gi.row_span), num_rows);
                if (gl_cur_r + sp > num_rows) gl_cur_r = 0U;
                gi.row = gl_cur_r;
                gi.row_span = sp;
                gl_cur_r = (gl_cur_r + sp < num_rows) ? (gl_cur_r + sp) : 0U;
            }
        }
    }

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
        const bool in_col_auto_fit =
            model.col_auto_fit && c >= model.col_auto_repeat_start && c < model.col_auto_repeat_end;
        col_collapsed[c] = (in_col_auto_fit && !col_has_item[c]);
        if (!col_collapsed[c]) ++active_col_cnt;
    }
    const size_t active_col_gaps = (active_col_cnt > 1U) ? (active_col_cnt - 1U) : 0U;
    const bool has_def_cols_for_fr =
        has_def_cols &&
        (vert_wm || !is_inline_display(cbox.style.display) ||
         (cbox.style.width.unit != GRAVITY_LEN_AUTO && cbox.style.width.unit != GRAVITY_LEN_NONE));
    auto col_track_is_definite = [&](size_t c) noexcept -> bool {
        if (c >= num_cols || col_collapsed[c]) return false;
        const GridTrackSpec& tr = model.cols[c];
        if (tr.is_minmax) return false;
        return tr.min_len.unit == GRAVITY_LEN_PX ||
               (has_def_cols_for_fr && track_fr(tr) > 0.0F) ||
               (has_def_cols &&
                (tr.min_len.unit == GRAVITY_LEN_PERCENT || tr.min_len.unit == GRAVITY_LEN_CALC));
    };

    std::vector<bool> row_has_item(num_rows, false);
    for (const GridPlacedItem& gi : model.placed) {
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) row_has_item[r] = true;
    }
    std::vector<bool> row_collapsed(num_rows, false);
    size_t active_row_cnt = 0U;
    for (size_t r = 0U; r < num_rows; ++r) {
        const bool in_row_auto_fit =
            model.row_auto_fit && r >= model.row_auto_repeat_start && r < model.row_auto_repeat_end;
        row_collapsed[r] = (in_row_auto_fit && !row_has_item[r]);
        if (!row_collapsed[r]) ++active_row_cnt;
    }
    const size_t active_row_gaps = (active_row_cnt > 1U) ? (active_row_cnt - 1U) : 0U;

    struct GridIntrinsicSpanItem {
        size_t start = 0U;
        size_t span = 0U;
        float min_c = 0.0F;
        float mc_c = 0.0F;
        float mxc_c = 0.0F;
        bool is_auto_min = false;
    };
    auto run_intrinsic_span_batches =
        [&](const std::vector<GridTrackSpec>& tracks,
            const std::vector<bool>& collapsed,
            const std::vector<float>& fc_cap,
            const std::vector<bool>& init_lim_inf,
            bool has_def_axis,
            float track_gap,
            const std::vector<GridIntrinsicSpanItem>& span_items,
            std::vector<float>& sizes,
            std::vector<float>& limits,
            std::vector<bool>& lim_inf) {
            const size_t n_tracks = tracks.size();
            size_t max_span = 1U;
            for (const GridIntrinsicSpanItem& it : span_items) {
                max_span = std::max(max_span, it.span);
            }
            std::vector<float> planned(n_tracks, 0.0F);
            std::vector<bool> span_lim_touched(n_tracks, false);
            auto is_intr_min = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
                const auto u = effective_min_len(tr).unit;
                const bool indef_pct =
                    (!has_def_axis && (u == GRAVITY_LEN_PERCENT || u == GRAVITY_LEN_CALC));
                return u == GRAVITY_LEN_AUTO || u == GRAVITY_LEN_MIN_CONTENT ||
                       u == GRAVITY_LEN_MAX_CONTENT || indef_pct;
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
                const bool indef_pct =
                    (!has_def_axis && (u == GRAVITY_LEN_PERCENT || u == GRAVITY_LEN_CALC));
                return track_fr(tr) <= 0.0F &&
                       (u == GRAVITY_LEN_MIN_CONTENT || u == GRAVITY_LEN_MAX_CONTENT ||
                        u == GRAVITY_LEN_AUTO || indef_pct);
            };
            auto is_mxc_or_auto_max = [&](size_t, const GridTrackSpec& tr) noexcept -> bool {
                const auto u = effective_max_len(tr).unit;
                const bool indef_pct =
                    (!has_def_axis && (u == GRAVITY_LEN_PERCENT || u == GRAVITY_LEN_CALC));
                return track_fr(tr) <= 0.0F &&
                       (u == GRAVITY_LEN_MAX_CONTENT || u == GRAVITY_LEN_AUTO || indef_pct);
            };
            for (size_t span_sz = 2U; span_sz <= max_span; ++span_sz) {
                std::fill(span_lim_touched.begin(), span_lim_touched.end(), false);
                auto run_span_batch = [&](auto contrib_selector, auto track_pred, bool into_limit) {
                    std::fill(planned.begin(), planned.end(), 0.0F);
                    for (const GridIntrinsicSpanItem& it : span_items) {
                        if (it.span != span_sz) continue;
                        /* CSS Grid L2 §11.5.3: items spanning a flexible track (incl. 0fr) do not
                         * distribute into non-flexible intrinsic tracks during these passes. */
                        bool spans_fr = false;
                        for (size_t k = it.start; k < it.start + it.span && k < n_tracks; ++k) {
                            if (!collapsed[k] && is_fr_track(tracks[k])) {
                                spans_fr = true;
                                break;
                            }
                        }
                        if (spans_fr) continue;
                        const float req = contrib_selector(it.min_c, it.mc_c, it.mxc_c);

                        size_t sp_gaps = 0U;
                        bool prev_act = false;
                        float cur_sum = 0.0F;
                        std::vector<size_t> elig;
                        for (size_t k = it.start; k < it.start + it.span && k < n_tracks; ++k) {
                            if (collapsed[k]) continue;
                            if (prev_act) ++sp_gaps;
                            prev_act = true;
                            const float cur_v =
                                into_limit ? (lim_inf[k] ? sizes[k] : limits[k]) : sizes[k];
                            cur_sum += cur_v;
                            if (track_pred(k, tracks[k])) elig.push_back(k);
                        }
                        cur_sum += track_gap * static_cast<float>(sp_gaps);
                        if (into_limit) {
                            for (const size_t ek : elig) span_lim_touched[ek] = true;
                        }
                        float rem = std::max(0.0F, req - cur_sum);
                        if (rem <= kEps || elig.empty()) continue;

                        auto has_intr_max_fn = [&](const GridTrackSpec& tr) noexcept -> bool {
                            const auto u = effective_max_len(tr).unit;
                            const bool indef_pct =
                                (!has_def_axis && (u == GRAVITY_LEN_PERCENT || u == GRAVITY_LEN_CALC));
                            return track_fr(tr) <= 0.0F &&
                                   (u == GRAVITY_LEN_MIN_CONTENT || u == GRAVITY_LEN_MAX_CONTENT ||
                                    u == GRAVITY_LEN_AUTO || indef_pct);
                        };
                        std::vector<float> add(elig.size(), 0.0F);
                        std::vector<bool> frozen(elig.size(), false);
                        bool relaxed_finite_cap = false;
                        bool span_lim_inf_expanded = false;
                        const bool has_elig_lim_inf = [&]() noexcept {
                            if (!into_limit) return false;
                            for (const size_t ek : elig) {
                                if (lim_inf[ek] && !is_fit_content_track(tracks[ek])) return true;
                            }
                            return false;
                        }();
                        while (rem > kEps) {
                            size_t active_k = 0U;
                            for (size_t ei = 0U; ei < elig.size(); ++ei) {
                                if (!frozen[ei]) ++active_k;
                            }
                            if (active_k == 0U) {
                                if (!relaxed_finite_cap) {
                                    relaxed_finite_cap = true;
                                    bool reopened = false;
                                    if (into_limit) {
                                        for (size_t ei = 0U; ei < elig.size(); ++ei) {
                                            const size_t k = elig[ei];
                                            if (is_fit_content_track(tracks[k]) && !init_lim_inf[k] &&
                                                limits[k] + add[ei] < fc_cap[k] - kEps) {
                                                frozen[ei] = false;
                                                reopened = true;
                                            }
                                        }
                                        if (!reopened && has_elig_lim_inf) {
                                            for (size_t ei = 0U; ei < elig.size(); ++ei) {
                                                frozen[ei] = false;
                                                reopened = true;
                                            }
                                        }
                                    } else {
                                        /* CSS Grid §11.5.1 (Distribute space beyond limits):
                                         * Prefer tracks in the item's span with an infinite growth limit
                                         * (when distributing past finite growth limits), otherwise reopen
                                         * eligible tracks with an intrinsic max sizing function before
                                         * falling back to all eligible tracks. */
                                        if (!span_lim_inf_expanded) {
                                            span_lim_inf_expanded = true;
                                            bool elig_has_mxc_max = false;
                                            for (const size_t ek : elig) {
                                                if (effective_max_len(tracks[ek]).unit == GRAVITY_LEN_MAX_CONTENT &&
                                                    !is_fit_content_track(tracks[ek])) {
                                                    elig_has_mxc_max = true;
                                                    break;
                                                }
                                            }
                                            for (size_t k = it.start; k < it.start + it.span && k < n_tracks; ++k) {
                                                if (collapsed[k] || !lim_inf[k] || is_fit_content_track(tracks[k])) continue;
                                                if (!has_intr_max_fn(tracks[k])) continue;
                                                if (elig_has_mxc_max &&
                                                    effective_max_len(tracks[k]).unit != GRAVITY_LEN_MAX_CONTENT) {
                                                    continue;
                                                }
                                                if (std::find(elig.begin(), elig.end(), k) == elig.end()) {
                                                    elig.push_back(k);
                                                    add.push_back(0.0F);
                                                    frozen.push_back(false);
                                                    reopened = true;
                                                }
                                            }
                                            if (reopened) {
                                                relaxed_finite_cap = false;
                                                continue;
                                            }
                                        }
                                        for (size_t ei = 0U; ei < elig.size(); ++ei) {
                                            if (has_intr_max_fn(tracks[elig[ei]])) {
                                                frozen[ei] = false;
                                                reopened = true;
                                            }
                                        }
                                        if (!reopened) {
                                            for (size_t ei = 0U; ei < elig.size(); ++ei) {
                                                frozen[ei] = false;
                                                reopened = true;
                                            }
                                        }
                                    }
                                    if (reopened) continue;
                                }
                                break;
                            }
                            const float share = rem / static_cast<float>(active_k);
                            float next_rem = 0.0F;
                            bool hit_cap = false;
                            for (size_t ei = 0U; ei < elig.size(); ++ei) {
                                if (frozen[ei]) continue;
                                const size_t k = elig[ei];
                                const float cur_v =
                                    into_limit ? (lim_inf[k] ? sizes[k] : limits[k]) : sizes[k];
                                float cap_v = into_limit ? fc_cap[k] : limits[k];
                                bool has_cap = into_limit ? is_fit_content_track(tracks[k])
                                                          : (!relaxed_finite_cap && !lim_inf[k]);
                                if (into_limit && !relaxed_finite_cap) {
                                    if (is_fit_content_track(tracks[k]) && !init_lim_inf[k]) {
                                        has_cap = true;
                                        cap_v = limits[k];
                                    } else if (has_elig_lim_inf && !lim_inf[k]) {
                                        has_cap = true;
                                        cap_v = limits[k];
                                    }
                                }
                                const float avail_room =
                                    has_cap ? std::max(0.0F, cap_v - (cur_v + add[ei])) : kInfinitySize;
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
                    for (size_t k = 0U; k < n_tracks; ++k) {
                        if (planned[k] > kEps) {
                            if (into_limit) {
                                const float base_l = lim_inf[k] ? sizes[k] : limits[k];
                                limits[k] = std::max(sizes[k], base_l + planned[k]);
                                lim_inf[k] = false;
                            } else {
                                sizes[k] += planned[k];
                                if (!lim_inf[k] && limits[k] < sizes[k]) limits[k] = sizes[k];
                            }
                        }
                    }
                };

                run_span_batch([](float i_min, float, float) { return i_min; }, is_intr_min, false);
                run_span_batch([](float, float i_mc, float) { return i_mc; }, is_mc_or_mxc_min, false);
                run_span_batch([](float, float, float i_mxc) { return i_mxc; }, is_mxc_min, false);
                for (size_t k = 0U; k < n_tracks; ++k) {
                    if (!lim_inf[k] && limits[k] < sizes[k]) limits[k] = sizes[k];
                }
                run_span_batch([](float, float i_mc, float) { return i_mc; }, is_intr_max, true);
                run_span_batch([](float, float, float i_mxc) { return i_mxc; }, is_mxc_or_auto_max, true);
                /* CSS Grid L2 §11.5.1 / §11.5.3: after growth-limit batches for a span group,
                 * mark tracks spanned in that group as finite (max(size, limit)) without touching
                 * unspanned tracks that still have infinite growth limits. */
                for (size_t k = 0U; k < n_tracks; ++k) {
                    if (span_lim_touched[k] && lim_inf[k]) {
                        limits[k] = std::max(limits[k], sizes[k]);
                        lim_inf[k] = false;
                    }
                }
            }

            /* CSS Grid L2 §11.5.4: After all non-flex spanning items (§11.5.3) complete,
             * distribute ALL items crossing flexible tracks (including span-1 flex items
             * and 0fr) simultaneously. Per §6.6, an item with an automatic minimum size
             * spanning 2+ tracks contributes 0 to intrinsic minimum distribution here. */
            auto run_flex_span_batch = [&](auto contrib_selector, auto min_pred,
                                           bool skip_auto_min_multi) {
                std::fill(planned.begin(), planned.end(), 0.0F);
                for (const GridIntrinsicSpanItem& it : span_items) {
                    if (skip_auto_min_multi && it.span >= 2U && it.is_auto_min) continue;
                    bool spans_fr = false;
                    size_t sp_gaps = 0U;
                    bool prev_act = false;
                    float cur_sum = 0.0F;
                    std::vector<size_t> elig;
                    float sum_elig_fr = 0.0F;
                    for (size_t k = it.start; k < it.start + it.span && k < n_tracks; ++k) {
                        if (collapsed[k]) continue;
                        if (prev_act) ++sp_gaps;
                        prev_act = true;
                        cur_sum += sizes[k];
                        if (is_fr_track(tracks[k])) {
                            spans_fr = true;
                            if (min_pred(k, tracks[k])) {
                                elig.push_back(k);
                                sum_elig_fr += std::max(0.0F, track_fr(tracks[k]));
                            }
                        }
                    }
                    if (!spans_fr || elig.empty()) continue;
                    cur_sum += track_gap * static_cast<float>(sp_gaps);
                    const float req = contrib_selector(it.min_c, it.mc_c, it.mxc_c);
                    const float rem = std::max(0.0F, req - cur_sum);
                    if (rem <= kEps) continue;
                    for (const size_t k : elig) {
                        const float share = (sum_elig_fr > kEps)
                                                ? (rem * std::max(0.0F, track_fr(tracks[k])) / sum_elig_fr)
                                                : (rem / static_cast<float>(elig.size()));
                        planned[k] = std::max(planned[k], share);
                    }
                }
                for (size_t k = 0U; k < n_tracks; ++k) {
                    if (planned[k] > kEps) {
                        sizes[k] += planned[k];
                        if (!lim_inf[k] && limits[k] < sizes[k]) limits[k] = sizes[k];
                    }
                }
            };
            run_flex_span_batch([](float i_min, float, float) { return i_min; }, is_intr_min, true);
            run_flex_span_batch([](float, float i_mc, float) { return i_mc; }, is_mc_or_mxc_min, false);
            run_flex_span_batch([](float, float, float i_mxc) { return i_mxc; }, is_mxc_min, false);
        };


    auto is_fixed_len = [&](GravityCssLength l, bool axis_def) noexcept -> bool {
        return l.unit == GRAVITY_LEN_PX ||
               (axis_def && (l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC));
    };

    /* CSS Grid L1 §11.1 step 4: When a definite-sized horizontal grid has auto tracks and
     * orthogonal writing-mode items, run an initial row sizing pass (with non-orthogonal items
     * laid out at container inline size) so column track sizing gets accurate orthogonal item
     * block-axis available sizes before the final row track sizing pass. */
    std::vector<float> orth_pre_row_h;
    const bool align_normal_or_stretch_pre =
        (cbox.style.align_content == GRAVITY_ALIGN_STRETCH) ||
        (cex != nullptr && (cex->align_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U);
    if (!vert_wm && align_normal_or_stretch_pre && has_def_cols && has_def_rows &&
        col_avail > kEps && block_avail > kEps &&
        num_rows > 0U && num_cols > 0U && !model.placed.empty()) {
        bool all_rows_pure_auto = true;
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            const GridTrackSpec& tr = model.rows[r];
            if (tr.is_minmax || track_fr(tr) > 0.0F || is_fit_content_track(tr) ||
                effective_min_len(tr).unit != GRAVITY_LEN_AUTO ||
                effective_max_len(tr).unit != GRAVITY_LEN_AUTO) {
                all_rows_pure_auto = false;
                break;
            }
        }
        bool all_cols_pure_auto = all_rows_pure_auto;
        for (size_t c = 0U; all_cols_pure_auto && c < num_cols; ++c) {
            if (col_collapsed[c]) continue;
            const GridTrackSpec& tr = model.cols[c];
            if (tr.is_minmax || track_fr(tr) > 0.0F || is_fit_content_track(tr) ||
                effective_min_len(tr).unit != GRAVITY_LEN_AUTO ||
                effective_max_len(tr).unit != GRAVITY_LEN_AUTO) {
                all_cols_pure_auto = false;
                break;
            }
        }
        bool has_orth_auto_item = false;
        bool has_sg_child = false;
        for (const GridPlacedItem& gi : model.placed) {
            const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
            if (gex != nullptr && (gex->grid_is_subgrid_cols || gex->grid_is_subgrid_rows)) {
                has_sg_child = true;
                break;
            }
            const BoxRecord& gb = tree->boxes[gi.box];
            if (gex != nullptr && is_vertical_writing_mode(gex->writing_mode) &&
                (gb.style.width.unit == GRAVITY_LEN_AUTO || gb.style.width.unit == GRAVITY_LEN_NONE) &&
                (gb.style.height.unit == GRAVITY_LEN_AUTO || gb.style.height.unit == GRAVITY_LEN_NONE)) {
                has_orth_auto_item = true;
            }
        }
        if (all_rows_pure_auto && all_cols_pure_auto && has_orth_auto_item && !has_sg_child) {
            std::vector<float> r1_h(num_rows, 0.0F);
            std::vector<float> r1_lim(num_rows, 0.0F);
            std::vector<bool> r1_inf(num_rows, true);
            std::vector<float> r1_fc_cap(num_rows, kInfinitySize);
            for (size_t r = 0U; r < num_rows; ++r) {
                if (row_collapsed[r]) continue;
                const GridTrackSpec& tr = model.rows[r];
                if (is_fit_content_track(tr)) {
                    r1_fc_cap[r] = std::max(0.0F, resolve_length_px(tr.max_len, block_avail, kInfinitySize));
                }
            }
            std::vector<float> r1_s1_mxc(num_rows, 0.0F);
            std::vector<bool> r1_has_s1(num_rows, false);
            std::vector<GridIntrinsicSpanItem> r1_spans;
            for (const GridPlacedItem& gi : model.placed) {
                const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
                const bool item_vert = (gex != nullptr && is_vertical_writing_mode(gex->writing_mode));
                float item_min = 0.0F;
                float item_max = 0.0F;
                tree->boxes[gi.box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
                FloatTracker fl_tmp;
                layout_box_node(tree, styles, gi.box, col_avail, 0.0F, !item_vert, opts, depth + 1U,
                                &fl_tmp, 0.0F, nullptr);
                const BoxRecord& done_b = tree->boxes[gi.box];
                const float h_blk = done_b.border_box.height + done_b.margin.top + done_b.margin.bottom;
                if (item_vert) {
                    item_max = h_blk;
                    const float mc_h = estimate_vertical_item_min_content_h(tree, gi.box, opts);
                    item_min = (mc_h > kEps) ? std::min(item_max, mc_h) : item_max;
                } else {
                    item_min = h_blk;
                    item_max = h_blk;
                }
                if (gi.row_span == 1U && !row_collapsed[gi.row]) {
                    r1_h[gi.row] = std::max(r1_h[gi.row], item_min);
                    r1_s1_mxc[gi.row] = std::max(r1_s1_mxc[gi.row], item_max);
                    r1_has_s1[gi.row] = true;
                } else if (gi.row_span > 1U) {
                    r1_spans.push_back(GridIntrinsicSpanItem{
                        gi.row, gi.row_span, item_min, item_min, item_max, true});
                }
            }
            for (size_t r = 0U; r < num_rows; ++r) {
                if (row_collapsed[r] || !r1_has_s1[r]) continue;
                r1_lim[r] = std::max(r1_h[r], std::min(r1_s1_mxc[r], r1_fc_cap[r]));
                r1_inf[r] = false;
            }
            const std::vector<bool> r1_init_inf = r1_inf;
            run_intrinsic_span_batches(model.rows, row_collapsed, r1_fc_cap, r1_init_inf,
                                       has_def_rows, model.row_gap, r1_spans, r1_h, r1_lim, r1_inf);
            float used_r1 = model.row_gap * static_cast<float>(active_row_gaps);
            for (size_t r = 0U; r < num_rows; ++r) {
                if (!row_collapsed[r]) used_r1 += r1_h[r];
            }
            float rem_r1 = std::max(0.0F, block_avail - used_r1);
            while (rem_r1 > kEps) {
                size_t grow_cnt = 0U;
                float min_headroom = kInfinitySize;
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (!row_collapsed[r] && !r1_inf[r] && r1_lim[r] > r1_h[r] + kEps) {
                        ++grow_cnt;
                        min_headroom = std::min(min_headroom, r1_lim[r] - r1_h[r]);
                    }
                }
                if (grow_cnt == 0U) break;
                const float step = std::min(min_headroom, rem_r1 / static_cast<float>(grow_cnt));
                if (step <= kEps) break;
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (!row_collapsed[r] && !r1_inf[r] && r1_lim[r] > r1_h[r] + kEps) {
                        const float add = std::min(step, r1_lim[r] - r1_h[r]);
                        r1_h[r] += add;
                        rem_r1 -= add;
                    }
                }
            }
            orth_pre_row_h = std::move(r1_h);
        }
    }

    auto grid_item_contribs = [&](const GridPlacedItem& gi,
                                  float& out_minimum,
                                  float& out_min_content,
                                  float& out_max_content) noexcept {
        const BoxRecord& gb = tree->boxes[gi.box];
        const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
        const GravityEdgeSizes gim = resolve_edges_px(gb.style.margin, 0.0F);
        if (vert_wm) {
            /* In vertical writing mode, grid inline tracks run along physical Y;
             * resolved item inline contributions come from Pass 1 measurement. */
            const float mv = gim.top + gim.bottom;
            out_minimum = mv;
            out_min_content = mv;
            out_max_content = mv;
            return;
        }
        const float mw = gim.left + gim.right;
        bool cyclic_col = false;
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
            if (col_collapsed[c]) continue;
            const GridTrackSpec& tr = model.cols[c];
            const bool col_def =
                !tr.is_minmax &&
                (tr.min_len.unit == GRAVITY_LEN_PX || track_fr(tr) > 0.0F ||
                 (has_def_cols &&
                  (tr.min_len.unit == GRAVITY_LEN_PERCENT || tr.min_len.unit == GRAVITY_LEN_CALC)));
            if (!col_def) { cyclic_col = true; break; }
        }
        const GravityEdgeSizes gp = resolve_edges_px(gb.style.padding, 0.0F);
        const GravityEdgeSizes gbr = resolve_edges_px(gb.style.border_width, 0.0F);
        const float hchr = gp.left + gp.right + gbr.left + gbr.right;
        const bool min_w_pct = is_pct_len(gb.style.min_width);
        const bool cap_w_pct = is_pct_len(gb.style.width) || is_pct_len(gb.style.max_width);
        out_min_content = gi.intr.min_content_width + mw;
        out_max_content = gi.intr.max_content_width + mw;
        if (!vert_wm && gi.row_span >= 1U && gex != nullptr &&
            is_vertical_writing_mode(gex->writing_mode)) {
            float est_row_h = 0.0F;
            if (!orth_pre_row_h.empty()) {
                size_t sp_gaps = 0U;
                bool prev_act = false;
                for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                    if (row_collapsed[r]) continue;
                    if (prev_act) ++sp_gaps;
                    prev_act = true;
                    est_row_h += orth_pre_row_h[r];
                }
                est_row_h += model.row_gap * static_cast<float>(sp_gaps);
            } else {
                est_row_h = estimate_item_row_avail_height(
                    model, gi.row, gi.row_span, block_avail, has_def_rows, tree, gi.box, &opts,
                    cbox.style.align_content);
            }
            const float orth_w = estimate_orthogonal_vert_item_width(tree, gi.box, est_row_h, opts);
            if (orth_w > 0.0F) {
                out_min_content = std::max(out_min_content, orth_w + mw);
                out_max_content = std::max(out_max_content, orth_w + mw);
            }
        }
        if (cyclic_col && min_w_pct && cap_w_pct) {
            out_minimum = hchr + mw;
            out_min_content = hchr + mw;
            out_max_content = hchr + mw;
            return;
        }
        /* CSS Grid L2 §6.6: replaced items with a percentage max-inline-size in an
         * intrinsic/cyclic track resolve their automatic minimum contribution to 0
         * (plus chrome/margins) so track sizing can fit the container before clamping. */
        const bool unspec_min_w_rep =
            (gb.style.min_width.unit == GRAVITY_LEN_AUTO || gb.style.min_width.unit == GRAVITY_LEN_NONE ||
             gex == nullptr || !gex->has_explicit_min_width);
        const bool auto_w_rep =
            (gb.style.width.unit == GRAVITY_LEN_AUTO || gb.style.width.unit == GRAVITY_LEN_NONE);
        if (cyclic_col && gb.has_intrinsic_hint && unspec_min_w_rep && auto_w_rep &&
            is_pct_len(gb.style.max_width)) {
            out_minimum = hchr + mw;
            return;
        }

        auto is_scroll_ov = [](GravityCssOverflow ov) noexcept -> bool {
            return ov != GRAVITY_OVERFLOW_VISIBLE && ov != GRAVITY_OVERFLOW_CLIP;
        };
        const bool ov_x_clips =
            is_scroll_ov(gb.style.overflow_x) ||
            (gex != nullptr && is_scroll_ov(gex->overflow_x));
        const bool unspec_min_w =
            (gb.style.min_width.unit == GRAVITY_LEN_AUTO || gb.style.min_width.unit == GRAVITY_LEN_NONE ||
             gex == nullptr || !gex->has_explicit_min_width);
        const bool w_behaves_auto =
            (gb.style.width.unit == GRAVITY_LEN_AUTO ||
             gb.style.width.unit == GRAVITY_LEN_NONE ||
             gb.style.width.unit == GRAVITY_LEN_STRETCH ||
             (cyclic_col && is_pct_len(gb.style.width)));
        if (!unspec_min_w) {
            if (cyclic_col && min_w_pct) {
                out_minimum = hchr + mw;
            } else if (gb.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT) {
                out_minimum = out_min_content;
            } else if (gb.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
                       gb.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT) {
                out_minimum = out_max_content;
            } else if (!w_behaves_auto && gb.style.width.unit == GRAVITY_LEN_PX) {
                /* CSS Grid §6.6 / §11.5: when preferred size does not behave as auto,
                 * minimum contribution is the min-content contribution floored by min-width. */
                float mv = resolve_box_prop_px(tree, gi.box, "min-width", gb.style.min_width,
                                               content_width, 0.0F);
                if (gb.style.box_sizing != GRAVITY_BOX_SIZING_BORDER_BOX) mv += hchr;
                out_minimum = std::max(out_min_content, mv + mw);
            } else {
                float mv = resolve_box_prop_px(tree, gi.box, "min-width", gb.style.min_width,
                                               content_width, 0.0F);
                if (gb.style.box_sizing != GRAVITY_BOX_SIZING_BORDER_BOX) mv += hchr;
                out_minimum = std::max(0.0F, mv + mw);
            }
        } else if (ov_x_clips && gb.style.width.unit != GRAVITY_LEN_PX) {
            out_minimum = hchr + mw;
        } else if (gb.style.width.unit == GRAVITY_LEN_AUTO ||
                   gb.style.width.unit == GRAVITY_LEN_NONE ||
                   gb.style.width.unit == GRAVITY_LEN_STRETCH) {
            bool all_fixed_max = true;
            float fixed_max_sum = 0.0F;
            size_t act_sp = 0U;
            for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                if (col_collapsed[c]) continue;
                const GravityCssLength mx_fn = effective_max_len(model.cols[c]);
                if (!is_fixed_len(mx_fn, has_def_cols)) {
                    all_fixed_max = false;
                    break;
                }
                fixed_max_sum += std::max(0.0F, resolve_length_px(mx_fn, col_avail, 0.0F));
                ++act_sp;
            }
            if (all_fixed_max && act_sp > 0U) {
                fixed_max_sum += model.col_gap * static_cast<float>(act_sp - 1U);
                out_minimum = std::min(out_min_content, std::max(hchr + mw, fixed_max_sum));
            } else {
                out_minimum = out_min_content;
            }
        } else {
            out_minimum = out_min_content;
        }
    };
    /* CSS Grid Level 2 §2.5: Collect intrinsic subgrid column contributions onto parent columns */
    std::vector<float> subgrid_col_min;
    std::vector<float> subgrid_col_max;
    std::vector<SubgridSpanContrib> subgrid_col_spans;
    collect_subgrid_col_contribs(tree, styles, model, cbox, c_wm, col_avail, opts,
                                 subgrid_col_min, subgrid_col_max, &subgrid_col_spans);

    auto is_auto_gl_col_item = [&](const GridPlacedItem& gi) noexcept -> bool {
        return gl_col_stack && !gi.has_explicit_col;
    };
    auto is_auto_gl_row_item = [&](const GridPlacedItem& gi) noexcept -> bool {
        return gl_row_stack && !gi.has_explicit_row;
    };
    float total_fr_col = 0.0F;
    for (size_t c = 0U; c < num_cols; ++c) {
        if (col_collapsed[c]) continue;
        const GridTrackSpec& tr = model.cols[c];
        const GravityCssLength mn_fn = effective_min_len(tr);
        const GravityCssLength mx_fn = effective_max_len(tr);
        if (is_fit_content_track(tr)) {
            col_fc_cap[c] = std::max(0.0F, resolve_length_px(tr.max_len, col_avail, kInfinitySize));
        }
        float c_min = subgrid_col_min[c], c_mc = subgrid_col_min[c], c_mxc = subgrid_col_max[c];
        bool has_span1_item = (subgrid_col_min[c] > 0.0F || subgrid_col_max[c] > 0.0F);
        for (const GridPlacedItem& gi : model.placed) {
            if ((gi.col == c || is_auto_gl_col_item(gi)) && gi.col_span == 1U) {
                if (subgrid_item_binds_parent_cols(tree, gi.box, vert_wm)) continue;
                /* CSS Grid L2 §11.5.2 / §11.5.4: span-1 items in flexible tracks participate
                 * simultaneously with multi-span flex-crossing items in §11.5.4. */
                if (!vert_wm && is_fr_track(tr)) continue;
                has_span1_item = true;
                float i_min = 0.0F, i_mc = 0.0F, i_mxc = 0.0F;
                grid_item_contribs(gi, i_min, i_mc, i_mxc);
                c_min = std::max(c_min, i_min);
                c_mc = std::max(c_mc, i_mc);
                c_mxc = std::max(c_mxc, i_mxc);
            }
        }
        if (is_fixed_len(mn_fn, has_def_cols)) {
            col_widths[c] = std::max(0.0F, resolve_length_px(mn_fn, col_avail, 0.0F));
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
        } else if (is_fixed_len(mx_fn, has_def_cols)) {
            col_max[c] = std::max(col_widths[c], resolve_length_px(mx_fn, col_avail, 0.0F));
            col_lim_inf[c] = false;
        } else {
            float intr_lim = 0.0F;
            if (mx_fn.unit == GRAVITY_LEN_MIN_CONTENT) intr_lim = c_mc;
            else if (mx_fn.unit == GRAVITY_LEN_MAX_CONTENT || mx_fn.unit == GRAVITY_LEN_AUTO) {
                intr_lim = std::min(c_mxc, col_fc_cap[c]);
            }
            col_max[c] = std::max(col_widths[c], intr_lim);
            col_lim_inf[c] = is_fit_content_track(tr) ? (c_mc == 0.0F && c_mxc == 0.0F)
                                                      : !has_span1_item;
        }
    }

    const std::vector<bool> col_init_lim_inf = col_lim_inf;
    std::vector<GridIntrinsicSpanItem> col_span_items;
    if (!vert_wm) {
        for (const GridPlacedItem& gi : model.placed) {
            const bool is_auto_gl = is_auto_gl_col_item(gi);
            const bool is_span1_fr = (gi.col_span == 1U && gi.col < num_cols &&
                                      is_fr_track(model.cols[gi.col]));
            if (!is_auto_gl && gi.col_span < 2U && !is_span1_fr) continue;
            const GravityComputedStyleExt* gex = box_ext(tree, gi.box);
            if (gex != nullptr) {
                const bool sg_orth = (is_vertical_writing_mode(gex->writing_mode) != vert_wm);
                if (sg_orth ? gex->grid_is_subgrid_rows : gex->grid_is_subgrid_cols) continue;
            }
            const BoxRecord& gb_sp = tree->boxes[gi.box];
            const bool unspec_min_w_sp =
                (gb_sp.style.min_width.unit == GRAVITY_LEN_AUTO ||
                 gb_sp.style.min_width.unit == GRAVITY_LEN_NONE ||
                 gex == nullptr || !gex->has_explicit_min_width);
            const bool auto_w_sp = (gb_sp.style.width.unit == GRAVITY_LEN_AUTO ||
                                    gb_sp.style.width.unit == GRAVITY_LEN_NONE ||
                                    gb_sp.style.width.unit == GRAVITY_LEN_STRETCH);
            float i_min = 0.0F, i_mc = 0.0F, i_mxc = 0.0F;
            grid_item_contribs(gi, i_min, i_mc, i_mxc);
            if (is_auto_gl) {
                const size_t sp = std::min(std::max<size_t>(1U, gi.col_span), num_cols);
                for (size_t sc = 0U; sc + sp <= num_cols; ++sc) {
                    if (sp == 1U && !is_fr_track(model.cols[sc])) continue;
                    bool any_col_collapsed = false;
                    for (size_t k = sc; k < sc + sp; ++k) {
                        if (col_collapsed[k]) { any_col_collapsed = true; break; }
                    }
                    if (any_col_collapsed) continue;
                    col_span_items.push_back(GridIntrinsicSpanItem{
                        sc, sp, i_min, i_mc, i_mxc, unspec_min_w_sp && auto_w_sp});
                }
            } else {
                col_span_items.push_back(GridIntrinsicSpanItem{
                    gi.col, gi.col_span, i_min, i_mc, i_mxc, unspec_min_w_sp && auto_w_sp});
            }
        }
    }
    for (const SubgridSpanContrib& sc : subgrid_col_spans) {
        col_span_items.push_back(GridIntrinsicSpanItem{
            sc.start_col, sc.span, sc.min_w, sc.min_w, std::max(sc.min_w, sc.max_w)});
    }
    const bool p_col_rev_sg = is_physical_axis_reversed(c_wm, cbox.style.direction, !vert_wm);
    const bool p_row_rev_sg = vert_wm && is_vertical_rl_order(c_wm);
    run_intrinsic_span_batches(model.cols, col_collapsed, col_fc_cap, col_init_lim_inf, has_def_cols,
                               model.col_gap, col_span_items, col_widths, col_max, col_lim_inf);

    float fixed_cols_w = model.col_gap * static_cast<float>(active_col_gaps);
    for (size_t c = 0U; c < num_cols; ++c) {
        if (!col_collapsed[c] && track_fr(model.cols[c]) <= 0.0F) fixed_cols_w += col_widths[c];
    }

    /* CSS Grid §11.6 & §11.7.2: Maximize tracks up to growth limit, then stretch `auto` tracks */
    const bool just_normal_or_stretch =
        (cbox.style.justify_content == GRAVITY_ALIGN_STRETCH) ||
        (cex != nullptr && (cex->justify_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U);
    auto finalize_col_positions = [&](std::vector<float>& out_col_x) {
        const float origin = vert_wm ? cbox.content_box.y : cbox.content_box.x;
        if (model.has_subgrid_col_offsets && model.subgrid_col_offsets.size() == num_cols) {
            out_col_x.resize(num_cols);
            for (size_t c = 0U; c < num_cols; ++c) {
                out_col_x[c] = origin + model.subgrid_col_offsets[c];
            }
            return;
        }
        float used_col_sum = model.col_gap * static_cast<float>(active_col_gaps);
        for (const float cw : col_widths) used_col_sum += cw;
        const bool col_rev = is_physical_axis_reversed(c_wm, cbox.style.direction, !vert_wm);
        float cx_start = 0.0F;
        float cx_step = model.col_gap;
        if (has_def_cols && active_col_cnt > 0U &&
            std::fabs(col_avail - used_col_sum) > kEps) {
            const uint8_t jc_fl = (cex != nullptr) ? cex->justify_content_flags : 0U;
            const bool jc_safe = ((jc_fl & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
            GravityCssAlign eff_just = cbox.style.justify_content;
            if ((jc_fl & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U && col_rev) {
                eff_just = mirror_align_for_reverse(eff_just, true);
            }
            compute_just_offsets(eff_just, jc_safe, col_avail - used_col_sum,
                                 active_col_cnt, model.col_gap, cx_start, cx_step);
        }
        out_col_x.assign(num_cols, origin + cx_start);
        if (col_rev) {
            const float rev_avail = has_def_cols ? col_avail : std::max(col_avail, used_col_sum);
            float cur = origin + rev_avail - cx_start;
            bool prev_act = false;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) {
                    out_col_x[c] = cur;
                } else {
                    if (prev_act) cur -= cx_step;
                    cur -= col_widths[c];
                    out_col_x[c] = cur;
                    prev_act = true;
                }
            }
        } else {
            float cur = origin + cx_start;
            bool prev_act = false;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) {
                    out_col_x[c] = cur;
                } else {
                    if (prev_act) cur += cx_step;
                    out_col_x[c] = cur;
                    cur += col_widths[c];
                    prev_act = true;
                }
            }
        }
    };
    /* CSS Grid L2 §11.7.1: "Find the Size of an Fr" iterative freeze algorithm. */
    auto find_grid_fr_size = [](const std::vector<GridTrackSpec>& tracks,
                                const std::vector<bool>& collapsed,
                                const std::vector<float>& base_sizes,
                                float gap_px,
                                size_t active_gaps,
                                float space_px) -> float {
        const size_t n = tracks.size();
        const float space_to_fill = std::max(0.0F, space_px);
        std::vector<bool> frozen(n, false);
        float leftover = space_to_fill - gap_px * static_cast<float>(active_gaps);
        for (size_t i = 0U; i < n; ++i) {
            if (collapsed[i]) { frozen[i] = true; continue; }
            if (track_fr(tracks[i]) <= kEps) {
                frozen[i] = true;
                leftover -= base_sizes[i];
            }
        }
        for (size_t iter = 0U; iter < n; ++iter) {
            float flex_sum = 0.0F;
            for (size_t i = 0U; i < n; ++i) {
                if (!frozen[i]) flex_sum += track_fr(tracks[i]);
            }
            if (flex_sum <= kEps) return 0.0F;
            const float hypot_fr = std::max(0.0F, leftover) / std::max(1.0F, flex_sum);
            bool any_frozen = false;
            for (size_t i = 0U; i < n; ++i) {
                if (frozen[i]) continue;
                const float fw = track_fr(tracks[i]);
                if (fw * hypot_fr < base_sizes[i] - kEps) {
                    frozen[i] = true;
                    leftover -= base_sizes[i];
                    any_frozen = true;
                }
            }
            if (!any_frozen) return hypot_fr;
        }
        return 0.0F;
    };
    auto resolve_col_distribution = [&](bool allow_stretch_auto) {
        fixed_cols_w = model.col_gap * static_cast<float>(active_col_gaps);
        float used_all_cols_w = fixed_cols_w;
        for (size_t c = 0U; c < num_cols; ++c) {
            if (col_collapsed[c]) continue;
            used_all_cols_w += col_widths[c];
            if (track_fr(model.cols[c]) <= 0.0F) fixed_cols_w += col_widths[c];
        }
        float avail_expand = std::max(0.0F, col_avail - used_all_cols_w);
        if (avail_expand > kEps) {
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
                        if (track_fr(model.cols[c]) <= 0.0F) fixed_cols_w += add;
                        avail_expand -= add;
                    }
                }
            }
        }
        if (total_fr_col > kEps) {
            const float px_per_fr_col = find_grid_fr_size(
                model.cols, col_collapsed, col_widths, model.col_gap, active_col_gaps, col_avail);
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) continue;
                const float fw = track_fr(model.cols[c]);
                if (fw > 0.0F) {
                    col_widths[c] = std::max(col_widths[c], fw * px_per_fr_col);
                }
            }
        }
        /* CSS Grid L2 §11.8: stretch auto tracks using any remaining free space (incl. sum(fr) < 1). */
        if (allow_stretch_auto && just_normal_or_stretch) {
            float post_used = model.col_gap * static_cast<float>(active_col_gaps);
            size_t auto_cnt = 0U;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) continue;
                post_used += col_widths[c];
                if (track_fr(model.cols[c]) <= kEps && !is_fit_content_track(model.cols[c]) &&
                    effective_max_len(model.cols[c]).unit == GRAVITY_LEN_AUTO) {
                    ++auto_cnt;
                }
            }
            const float rem_stretch = col_avail - post_used;
            if (auto_cnt > 0U && rem_stretch > kEps) {
                const float add = rem_stretch / static_cast<float>(auto_cnt);
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (!col_collapsed[c] && track_fr(model.cols[c]) <= kEps &&
                        !is_fit_content_track(model.cols[c]) &&
                        effective_max_len(model.cols[c]).unit == GRAVITY_LEN_AUTO) {
                        col_widths[c] += add;
                        fixed_cols_w += add;
                    }
                }
            }
        }
        /* CSS Grid §11.6: in vertical writing modes with indefinite inline (block) size,
         * maximize non-infinite tracks up to their growth limits unless under a min-content
         * constraint. */
        if (vert_wm && !has_def_cols) {
            bool under_min_content_h = (cbox.style.height.unit == GRAVITY_LEN_MIN_CONTENT);
            if (!under_min_content_h &&
                (cbox.style.height.unit == GRAVITY_LEN_AUTO ||
                 cbox.style.height.unit == GRAVITY_LEN_NONE)) {
                for (GravityBoxId p = cbox.parent; p != GRAVITY_BOX_INVALID && p < tree->boxes.size();
                     p = tree->boxes[p].parent) {
                    const BoxRecord& pb = tree->boxes[p];
                    if (pb.style.height.unit == GRAVITY_LEN_MIN_CONTENT) {
                        under_min_content_h = true;
                        break;
                    }
                    if (pb.style.height.unit != GRAVITY_LEN_AUTO &&
                        pb.style.height.unit != GRAVITY_LEN_NONE) {
                        break;
                    }
                }
            }
            if (!under_min_content_h) {
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (col_collapsed[c] || track_fr(model.cols[c]) > 0.0F) continue;
                    if (!col_lim_inf[c] && col_max[c] > col_widths[c] + kEps) {
                        const float add = col_max[c] - col_widths[c];
                        col_widths[c] = col_max[c];
                        fixed_cols_w += add;
                    }
                }
            }
        }
    };
    resolve_col_distribution(!vert_wm);

    std::vector<float> col_x;
    finalize_col_positions(col_x);

    /* Layout each placed item and accumulate block-axis (row) sizes */

    std::vector<float> row_heights(num_rows, 0.0F);
    std::vector<float> row_limits(num_rows, 0.0F);
    std::vector<bool> row_lim_inf(num_rows, false);
    std::vector<float> row_fc_cap(num_rows, kInfinitySize);
    for (size_t r = 0U; r < num_rows; ++r) {
        if (row_collapsed[r]) continue;
        const GridTrackSpec& rtr = model.rows[r];
        if (is_fit_content_track(rtr)) {
            row_fc_cap[r] = std::max(0.0F, resolve_length_px(rtr.max_len, block_avail, kInfinitySize));
        } else {
            const GravityCssLength rmx = effective_max_len(rtr);
            if (is_fixed_len(rmx, has_def_rows)) {
                row_fc_cap[r] = std::max(0.0F, resolve_length_px(rmx, block_avail, kInfinitySize));
            }
        }
        row_heights[r] = eval_track_min_px(rtr, block_avail, 0.0F, 0.0F);
        const float fw = track_fr(rtr);
        if (fw > 0.0F) {
            row_limits[r] = row_heights[r];
            row_lim_inf[r] = true;
        } else {
            const GravityCssLength rmx = effective_max_len(rtr);
            if (is_fixed_len(rmx, has_def_rows)) {
                row_limits[r] = std::max(row_heights[r], resolve_length_px(rmx, block_avail, 0.0F));
                row_lim_inf[r] = false;
            } else {
                row_limits[r] = row_heights[r];
                row_lim_inf[r] = true;
            }
        }
    }

    auto span_col_bounds = [&](size_t c_start, size_t c_span, float& out_x, float& out_w) noexcept {
        if (num_cols == 0U || c_start >= num_cols || c_span == 0U) {
            out_x = vert_wm ? cbox.content_box.y : cbox.content_box.x;
            out_w = 0.0F;
            return;
        }
        const size_t c_end = std::min(num_cols - 1U, c_start + c_span - 1U);
        const float left = std::min(col_x[c_start], col_x[c_end]);
        float right = std::max(col_x[c_start] + col_widths[c_start],
                               col_x[c_end] + col_widths[c_end]);
        if (model.has_subgrid_col_offsets && c_span > 1U && c_start == 0U && c_end + 1U == num_cols) {
            const float cb_end = (vert_wm ? cbox.content_box.y : cbox.content_box.x) + col_avail;
            right = std::min(right, std::max(left, cb_end));
        }
        out_x = left;
        out_w = std::max(0.0F, right - left);
    };
    auto span_width_cols = [&](size_t c_start, size_t c_span) noexcept -> float {
        float sx = 0.0F, sw = 0.0F;
        span_col_bounds(c_start, c_span, sx, sw);
        return sw;
    };

    auto row_track_is_definite = [&](size_t r) noexcept -> bool {
        if (r >= num_rows || row_collapsed[r]) return false;
        const GridTrackSpec& tr = model.rows[r];
        if (tr.is_minmax) return false;
        return tr.min_len.unit == GRAVITY_LEN_PX ||
               (has_def_rows &&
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
    auto has_ratio_definite_opposite = [](const BoxRecord& b,
                                          const GravityComputedStyleExt* ex,
                                          bool opposite_is_height,
                                          bool track_is_def) noexcept -> bool {
        if (ex == nullptr || !ex->has_aspect_ratio || ex->aspect_ratio <= 0.0F) return false;
        const GravityCssLength opp = opposite_is_height ? b.style.height : b.style.width;
        if (opp.unit == GRAVITY_LEN_PX) return true;
        if (track_is_def && (opp.unit == GRAVITY_LEN_PERCENT || opp.unit == GRAVITY_LEN_CALC)) {
            return true;
        }
        return false;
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
    std::vector<GridIntrinsicSpanItem> row_span_items;
    std::vector<float> row_span1_mc(num_rows, 0.0F);
    std::vector<float> row_span1_mxc(num_rows, 0.0F);
    std::vector<bool> row_has_span1(num_rows, false);
    bool vert_cols_expanded = false;
    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        const float cell_inline =
            (gl_row_stack && !vert_wm && model.explicit_col_count == 0U && content_width > 0.0F)
                ? content_width
                : span_width_cols(gi.col, gi.col_span);
        bool rows_def = (gi.row_span > 0U);
        float def_cell_block = model.row_gap * static_cast<float>(gi.row_span > 1U ? gi.row_span - 1U : 0U);
        if (gl_col_stack && !vert_wm && has_definite_height) {
            /* CSS Grid Lanes L3 §4.1: in column grid-lanes, the stacking axis has no
             * track grid; item percentage block sizes resolve against the definite
             * container content height. */
            rows_def = true;
            def_cell_block = content_height;
        } else {
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                if (!row_track_is_definite(r)) {
                    rows_def = false;
                    break;
                }
                def_cell_block += row_heights[r];
            }
        }
        const float pass1_w = vert_wm ? (rows_def ? def_cell_block : content_width) : cell_inline;
        const float pass1_h = vert_wm ? cell_inline : (rows_def ? def_cell_block : 0.0F);
        item_pass1_avail_h[gi_idx] = pass1_h;

        BoxRecord& ib = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GravityCssAlign raw_j =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self : default_just_items;
        const uint8_t j_flags =
            (iex != nullptr && iex->has_justify_self) ? iex->justify_self_flags : default_just_flags;
        const bool has_h_auto_m = (ib.style.margin.left.unit == GRAVITY_LEN_AUTO ||
                                   ib.style.margin.right.unit == GRAVITY_LEN_AUTO);
        const bool has_v_auto_m = (ib.style.margin.top.unit == GRAVITY_LEN_AUTO ||
                                   ib.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
        const bool item_vert1 = (iex != nullptr) && is_vertical_writing_mode(iex->writing_mode);
        const bool sg_phys_x1 =
            (iex != nullptr) && (item_vert1 ? iex->grid_is_subgrid_rows : iex->grid_is_subgrid_cols);
        const bool sg_phys_y1 =
            (iex != nullptr) && (item_vert1 ? iex->grid_is_subgrid_cols : iex->grid_is_subgrid_rows);
        const bool is_ratio_inline_def = has_ratio_definite_opposite(ib, iex, !vert_wm, rows_def);
        const bool is_ratio_block_def = has_ratio_definite_opposite(ib, iex, vert_wm, true);
        const bool normal_stretch_locked_j1 =
            ib.has_intrinsic_hint && !is_stretchable_form_control(tree->document, ib.dom_node, iex, &ib, vert_wm);
        const bool normal_stretch_locked_a1 =
            ib.has_intrinsic_hint && !is_stretchable_form_control(tree->document, ib.dom_node);
        GravityCssAlign j_align =
            resolve_grid_item_align(raw_j, j_flags, normal_stretch_locked_j1 || is_ratio_inline_def,
                                    vert_wm ? has_v_auto_m : has_h_auto_m);
        const GravityCssAlign raw_a =
            ib.style.has_align_self ? ib.style.align_self : cbox.style.align_items;
        const uint8_t a_flags =
            ib.style.has_align_self ? (iex != nullptr ? iex->align_self_flags : 0U) : default_align_flags;
        GravityCssAlign a_align =
            resolve_grid_item_align(raw_a, a_flags, normal_stretch_locked_a1 || is_ratio_block_def,
                                    vert_wm ? has_h_auto_m : has_v_auto_m);
        if (vert_wm ? sg_phys_y1 : sg_phys_x1) j_align = GRAVITY_ALIGN_STRETCH;
        if (vert_wm ? sg_phys_x1 : sg_phys_y1) a_align = GRAVITY_ALIGN_STRETCH;

        const GravityCssAlign x_align = vert_wm ? a_align : j_align;
        const GravityCssAlign y_align = vert_wm ? j_align : a_align;
        const bool item_auto_w = sg_phys_x1 ||
            (ib.style.width.unit == GRAVITY_LEN_AUTO || ib.style.width.unit == GRAVITY_LEN_NONE);
        const bool item_auto_h = sg_phys_y1 ||
            (ib.style.height.unit == GRAVITY_LEN_AUTO || ib.style.height.unit == GRAVITY_LEN_NONE);
        const bool def_x_cell = vert_wm ? rows_def : true;
        const bool shrink_item_w = !def_x_cell || (x_align != GRAVITY_ALIGN_STRETCH && item_auto_w);

        bool cols_def = (gi.col_span > 0U);
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
            if (!col_track_is_definite(c)) {
                cols_def = false;
                break;
            }
        }
        const GravityCssLength saved_iw1 = ib.style.width;
        const GravityCssLength saved_iminw1 = ib.style.min_width;
        const GravityCssLength saved_imaxw1 = ib.style.max_width;
        const GravityCssLength saved_ih = ib.style.height;
        const GravityCssLength saved_iminh1 = ib.style.min_height;
        const GravityCssLength saved_imaxh1 = ib.style.max_height;
        if (sg_phys_x1) {
            const GravityCssLength auto_l{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ib.style.width = auto_l;
            ib.style.min_width = auto_l;
            ib.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
        }
        if (sg_phys_y1) {
            const GravityCssLength auto_l{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ib.style.height = auto_l;
            ib.style.min_height = auto_l;
            ib.style.max_height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
        }
        const bool ib_ov_y_clips =
            (ib.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) ||
            (iex != nullptr && iex->overflow_y != GRAVITY_OVERFLOW_VISIBLE);
        const bool gl_no_y_stretch1 = (gl_col_stack && !vert_wm);
        if (!gl_no_y_stretch1 && y_align == GRAVITY_ALIGN_STRETCH && item_auto_h && !ib.has_intrinsic_hint &&
            (ib.kind == GRAVITY_BOX_GRID || ib.kind == GRAVITY_BOX_FLEX ||
             (ib.kind == GRAVITY_BOX_BLOCK && ((vert_wm ? cols_def : rows_def) || ib_ov_y_clips))) &&
            (vert_wm ? cols_def : rows_def)) {
            const float tgt_total_h = vert_wm ? cell_inline : pass1_h;
            const float edge_basis1 = vert_wm ? pass1_h : pass1_w;
            const GravityEdgeSizes ipd = resolve_box_edges_px(tree, gi.box, false, edge_basis1);
            const GravityEdgeSizes ibr = resolve_edges_px(ib.style.border_width, edge_basis1);
            const GravityEdgeSizes img = resolve_box_edges_px(tree, gi.box, true, edge_basis1);
            const float vch = ipd.top + ipd.bottom + ibr.top + ibr.bottom + img.top + img.bottom;
            const float tgt_h = (ib.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                    ? std::max(0.0F, tgt_total_h - img.top - img.bottom)
                                    : std::max(0.0F, tgt_total_h - vch);
            ib.style.height = GravityCssLength{GRAVITY_LEN_PX, tgt_h, 0.0F};
        }

        ib.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const bool is_subgrid_child =
            (iex != nullptr && (iex->grid_is_subgrid_cols || iex->grid_is_subgrid_rows));
        const GravityCssWritingMode sg_wm = (iex != nullptr) ? iex->writing_mode : c_wm;
        const bool sg_vert = is_vertical_writing_mode(sg_wm);
        const bool sg_orth = (sg_vert != vert_wm);
        const bool sg_col_rev = is_physical_axis_reversed(sg_wm, ib.style.direction, !sg_vert);
        const bool sg_row_rev = sg_vert && is_vertical_rl_order(sg_wm);
        auto build_subgrid_axis_geom = [](const std::vector<float>& p_pos,
                                          const std::vector<float>& p_sz,
                                          size_t p_start,
                                          size_t p_span,
                                          float p_gap,
                                          float sg_gap,
                                          float sg_lo_chrome,
                                          float sg_hi_chrome,
                                          bool p_rev,
                                          bool sg_rev,
                                          const std::vector<std::vector<std::string>>& p_names,
                                          std::vector<float>& out_w,
                                          std::vector<float>& out_off,
                                          std::vector<std::vector<std::string>>& out_names) {
            out_w.clear();
            out_off.clear();
            out_names.clear();
            if (p_span == 0U || p_start + p_span > p_sz.size() || p_start + p_span > p_pos.size()) return;
            const size_t p_end = p_start + p_span - 1U;
            const float area_lo = std::min(p_pos[p_start], p_pos[p_end]);
            const float content_lo = area_lo + sg_lo_chrome;
            const float half_diff = (sg_gap - p_gap) * kHalf;
            const bool same_order = (sg_rev == p_rev);
            out_w.reserve(p_span);
            out_off.reserve(p_span);
            for (size_t li = 0U; li < p_span; ++li) {
                const size_t p_idx = same_order ? (p_start + li) : (p_end - li);
                const float t_l = p_pos[p_idx];
                const float t_r = p_pos[p_idx] + p_sz[p_idx];
                const bool phys_left_outer = p_rev ? (p_idx == p_end) : (p_idx == p_start);
                const bool phys_right_outer = p_rev ? (p_idx == p_start) : (p_idx == p_end);
                const float adj_l = t_l + (phys_left_outer ? sg_lo_chrome : half_diff);
                const float adj_r = t_r - (phys_right_outer ? sg_hi_chrome : half_diff);
                out_w.push_back(std::max(0.0F, adj_r - adj_l));
                out_off.push_back(adj_l - content_lo);
            }
            if (!p_names.empty()) {
                out_names.resize(p_span + 1U);
                for (size_t li = 0U; li <= p_span; ++li) {
                    const size_t n_idx = same_order ? (p_start + li) : (p_start + p_span - li);
                    if (n_idx < p_names.size()) out_names[li] = p_names[n_idx];
                }
            }
        };
        if (is_subgrid_child) {
            SubgridAxisOverride sg_ov{};
            const GravityEdgeSizes sg_pad = resolve_edges_px(ib.style.padding, content_width);
            const GravityEdgeSizes sg_brd = resolve_edges_px(ib.style.border_width, content_width);
            const GravityEdgeSizes sg_mrg = resolve_edges_px(ib.style.margin, content_width);
            const float x_lo_chr = sg_pad.left + sg_brd.left + sg_mrg.left;
            const float x_hi_chr = sg_pad.right + sg_brd.right + sg_mrg.right;
            const float y_lo_chr = sg_pad.top + sg_brd.top + sg_mrg.top;
            const float y_hi_chr = sg_pad.bottom + sg_brd.bottom + sg_mrg.bottom;
            const float sg_col_gap =
                (ib.style.column_gap.unit != GRAVITY_LEN_NONE)
                    ? resolve_box_prop_px(tree, gi.box, "column-gap", ib.style.column_gap,
                                          sg_vert ? block_avail : col_avail, sg_orth ? model.row_gap : model.col_gap)
                    : (sg_orth ? model.row_gap : model.col_gap);
            const float sg_row_gap =
                (ib.style.row_gap.unit != GRAVITY_LEN_NONE)
                    ? resolve_box_prop_px(tree, gi.box, "row-gap", ib.style.row_gap,
                                          sg_vert ? col_avail : block_avail, sg_orth ? model.col_gap : model.row_gap)
                    : (sg_orth ? model.col_gap : model.row_gap);
            sg_ov.has_col_gap = iex->grid_is_subgrid_cols;
            sg_ov.col_gap = sg_col_gap;
            sg_ov.has_row_gap = iex->grid_is_subgrid_rows;
            sg_ov.row_gap = sg_row_gap;

            auto copy_subgrid_line_names = [](const std::vector<std::vector<std::string>>& p_names,
                                              size_t p_start,
                                              size_t p_span,
                                              bool same_order,
                                              std::vector<std::vector<std::string>>& out_names) {
                out_names.clear();
                if (p_span == 0U || p_names.empty()) return;
                out_names.resize(p_span + 1U);
                for (size_t li = 0U; li <= p_span; ++li) {
                    const size_t n_idx = same_order ? (p_start + li) : (p_start + p_span - li);
                    if (n_idx < p_names.size()) out_names[li] = p_names[n_idx];
                }
            };
            if (!sg_orth) {
                if (iex->grid_is_subgrid_cols && (!vert_wm || cols_def)) {
                    sg_ov.has_cols = true;
                    sg_ov.has_col_offsets = true;
                    build_subgrid_axis_geom(
                        col_x, col_widths, gi.col, gi.col_span, model.col_gap, sg_col_gap,
                        vert_wm ? y_lo_chr : x_lo_chr, vert_wm ? y_hi_chr : x_hi_chr,
                        p_col_rev_sg, sg_col_rev, model.col_line_names,
                        sg_ov.col_widths, sg_ov.col_offsets, sg_ov.col_line_names);
                } else if (iex->grid_is_subgrid_cols) {
                    sg_ov.auto_cols_from_span = true;
                    sg_ov.span_col_count = std::max<size_t>(1U, gi.col_span);
                    copy_subgrid_line_names(model.col_line_names, gi.col, gi.col_span,
                                            (sg_col_rev == p_col_rev_sg), sg_ov.col_line_names);
                }
                if (iex->grid_is_subgrid_rows && rows_def) {
                    sg_ov.has_rows = true;
                    sg_ov.has_row_offsets = true;
                    std::vector<float> cur_row_pos(num_rows, vert_wm ? cbox.content_box.x : cbox.content_box.y);
                    {
                        float pcur = vert_wm ? cbox.content_box.x : cbox.content_box.y;
                        if (p_row_rev_sg) pcur += block_avail;
                        bool prev_a = false;
                        for (size_t r = 0U; r < num_rows; ++r) {
                            if (row_collapsed[r]) { cur_row_pos[r] = pcur; continue; }
                            if (prev_a) pcur += p_row_rev_sg ? -model.row_gap : model.row_gap;
                            if (p_row_rev_sg) pcur -= row_heights[r];
                            cur_row_pos[r] = pcur;
                            if (!p_row_rev_sg) pcur += row_heights[r];
                            prev_a = true;
                        }
                    }
                    build_subgrid_axis_geom(
                        cur_row_pos, row_heights, gi.row, gi.row_span, model.row_gap, sg_row_gap,
                        vert_wm ? x_lo_chr : y_lo_chr, vert_wm ? x_hi_chr : y_hi_chr,
                        p_row_rev_sg, sg_row_rev, model.row_line_names,
                        sg_ov.row_heights, sg_ov.row_offsets, sg_ov.row_line_names);
                } else if (iex->grid_is_subgrid_rows) {
                    sg_ov.auto_rows_from_span = true;
                    sg_ov.span_row_count = std::max<size_t>(1U, gi.row_span);
                    copy_subgrid_line_names(model.row_line_names, gi.row, gi.row_span,
                                            (sg_row_rev == p_row_rev_sg), sg_ov.row_line_names);
                }
            } else {
                /* Orthogonal subgrid: subgrid cols align with parent rows (physical Y if parent horiz);
                 * subgrid rows align with parent cols (physical X if parent horiz). */
                if (iex->grid_is_subgrid_rows && (!vert_wm || cols_def)) {
                    sg_ov.has_rows = true;
                    sg_ov.has_row_offsets = true;
                    build_subgrid_axis_geom(
                        col_x, col_widths, gi.col, gi.col_span, model.col_gap, sg_row_gap,
                        vert_wm ? y_lo_chr : x_lo_chr, vert_wm ? y_hi_chr : x_hi_chr,
                        p_col_rev_sg, sg_row_rev, model.col_line_names,
                        sg_ov.row_heights, sg_ov.row_offsets, sg_ov.row_line_names);
                } else if (iex->grid_is_subgrid_rows) {
                    sg_ov.auto_rows_from_span = true;
                    sg_ov.span_row_count = std::max<size_t>(1U, gi.col_span);
                    copy_subgrid_line_names(model.col_line_names, gi.col, gi.col_span,
                                            (sg_row_rev == p_col_rev_sg), sg_ov.row_line_names);
                }
                if (iex->grid_is_subgrid_cols && rows_def) {
                    sg_ov.has_cols = true;
                    sg_ov.has_col_offsets = true;
                    std::vector<float> cur_row_pos(num_rows, vert_wm ? cbox.content_box.x : cbox.content_box.y);
                    {
                        float pcur = vert_wm ? cbox.content_box.x : cbox.content_box.y;
                        if (p_row_rev_sg) pcur += block_avail;
                        bool prev_a = false;
                        for (size_t r = 0U; r < num_rows; ++r) {
                            if (row_collapsed[r]) { cur_row_pos[r] = pcur; continue; }
                            if (prev_a) pcur += p_row_rev_sg ? -model.row_gap : model.row_gap;
                            if (p_row_rev_sg) pcur -= row_heights[r];
                            cur_row_pos[r] = pcur;
                            if (!p_row_rev_sg) pcur += row_heights[r];
                            prev_a = true;
                        }
                    }
                    build_subgrid_axis_geom(
                        cur_row_pos, row_heights, gi.row, gi.row_span, model.row_gap, sg_col_gap,
                        vert_wm ? x_lo_chr : y_lo_chr, vert_wm ? x_hi_chr : y_hi_chr,
                        p_row_rev_sg, sg_col_rev, model.row_line_names,
                        sg_ov.col_widths, sg_ov.col_offsets, sg_ov.col_line_names);
                } else if (iex->grid_is_subgrid_cols) {
                    sg_ov.auto_cols_from_span = true;
                    sg_ov.span_col_count = std::max<size_t>(1U, gi.row_span);
                    copy_subgrid_line_names(model.row_line_names, gi.row, gi.row_span,
                                            (sg_col_rev == p_row_rev_sg), sg_ov.col_line_names);
                }
            }
            tree->subgrid_overrides[gi.box] = std::move(sg_ov);
        }
        const bool saved_stretched = ib.is_stretched_grid_item;
        const bool patched_fc_max_h = false;
        ib.is_stretched_grid_item = (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w && def_x_cell);
        FloatTracker fl_tmp;
        layout_box_node(tree, styles, gi.box, pass1_w, pass1_h, !shrink_item_w, opts, depth + 1U,
                        &fl_tmp, 0.0F, nullptr);
        (void)patched_fc_max_h;
        const bool subgrid_binds_parent_rows =
            (iex != nullptr) && (sg_orth ? iex->grid_is_subgrid_cols : iex->grid_is_subgrid_rows);
        const bool subgrid_binds_parent_cols =
            (iex != nullptr) && (sg_orth ? iex->grid_is_subgrid_rows : iex->grid_is_subgrid_cols);
        GridModel sg_child_m;
        bool has_sg_child_m = false;
        if ((subgrid_binds_parent_rows && !rows_def) || (vert_wm && subgrid_binds_parent_cols)) {
            build_grid_model(tree, styles, gi.box, pass1_w, pass1_h, opts, false, sg_child_m);
            has_sg_child_m = true;
        }
        if (subgrid_binds_parent_rows && !rows_def && has_sg_child_m) {
            /* Pull Pass-1 resolved subgrid track sizes onto parent row_heights! */
            const BoxRecord& p_done = tree->boxes[gi.box];
            const float sg_gap_used = sg_orth ? sg_child_m.col_gap : sg_child_m.row_gap;
            const float r_lo_chr = vert_wm ? (p_done.padding.left + p_done.border.left + p_done.margin.left)
                                           : (p_done.padding.top + p_done.border.top + p_done.margin.top);
            const float r_hi_chr = vert_wm ? (p_done.padding.right + p_done.border.right + p_done.margin.right)
                                           : (p_done.padding.bottom + p_done.border.bottom + p_done.margin.bottom);
            const float r_start_chr = p_row_rev_sg ? r_hi_chr : r_lo_chr;
            const float r_end_chr = p_row_rev_sg ? r_lo_chr : r_hi_chr;
            std::vector<float> sg_rh(gi.row_span, 0.0F);
            std::vector<bool> sg_has_item(gi.row_span, false);
            const bool same_row_order =
                sg_orth ? (sg_col_rev == p_row_rev_sg) : (sg_row_rev == p_row_rev_sg);
            const auto child_res_it = tree->subgrid_overrides.find(gi.box);
            const bool has_child_res =
                (child_res_it != tree->subgrid_overrides.end() && child_res_it->second.has_resolved);
            const std::vector<float>* res_axis =
                has_child_res
                    ? &(sg_orth ? child_res_it->second.resolved_col_widths
                                : child_res_it->second.resolved_row_heights)
                    : nullptr;
            if (res_axis != nullptr && !res_axis->empty()) {
                const size_t n_copy = std::min(gi.row_span, res_axis->size());
                for (size_t li = 0U; li < n_copy; ++li) {
                    const size_t mapped_i = same_row_order ? li : (gi.row_span - 1U - li);
                    sg_rh[mapped_i] = (*res_axis)[li];
                    if ((*res_axis)[li] > kEps) sg_has_item[mapped_i] = true;
                }
            }
            for (const GridPlacedItem& sgi : sg_child_m.placed) {
                const size_t local_idx = sg_orth ? sgi.col : sgi.row;
                const size_t local_sp = sg_orth ? sgi.col_span : sgi.row_span;
                if (local_sp == 0U || local_idx >= gi.row_span) continue;
                const size_t cl_sp = std::min(local_sp, gi.row_span - local_idx);
                const size_t mapped_i = same_row_order ? local_idx : (gi.row_span - local_idx - cl_sp);
                for (size_t k = 0U; k < cl_sp; ++k) sg_has_item[mapped_i + k] = true;
                if (res_axis != nullptr && !res_axis->empty()) continue;
                const BoxRecord& sb = tree->boxes[sgi.box];
                const float sh = vert_wm
                                     ? (sb.border_box.width + sb.margin.left + sb.margin.right)
                                     : (sb.border_box.height + sb.margin.top + sb.margin.bottom);
                if (cl_sp == 1U) {
                    sg_rh[mapped_i] = std::max(sg_rh[mapped_i], sh);
                } else if (gi.row + mapped_i < num_rows) {
                    const float half_d = (sg_gap_used - model.row_gap) * kHalf;
                    float span_d = 0.0F;
                    if (mapped_i > 0U) span_d += half_d;
                    if (mapped_i + cl_sp < gi.row_span) span_d += half_d;
                    span_d -= (sg_gap_used - model.row_gap) * static_cast<float>(cl_sp - 1U);
                    if (mapped_i == 0U) span_d += r_start_chr;
                    if (mapped_i + cl_sp == gi.row_span) span_d += r_end_chr;
                    const float req_v = std::max(0.0F, sh + span_d);
                    row_span_items.push_back(
                        GridIntrinsicSpanItem{gi.row + mapped_i, cl_sp, req_v, req_v, req_v});
                }
            }
            std::vector<float> sg_raw(gi.row_span, 0.0F);
            float neg_excess = 0.0F;
            for (size_t r = 0U; r < gi.row_span && (gi.row + r) < num_rows; ++r) {
                const float gap_d = sg_has_item[r]
                                        ? subgrid_edge_gap_delta(r, gi.row_span, sg_gap_used, model.row_gap)
                                        : 0.0F;
                float add_chr = gap_d;
                if (r == 0U) add_chr += r_start_chr;
                if (r + 1U == gi.row_span) add_chr += r_end_chr;
                const float raw_v = sg_rh[r] + add_chr;
                sg_raw[r] = raw_v;
                if (raw_v < 0.0F && !row_track_is_definite(gi.row + r)) neg_excess += -raw_v;
            }
            for (size_t r = 0U; r < gi.row_span && (gi.row + r) < num_rows; ++r) {
                if (!row_track_is_definite(gi.row + r)) {
                    float sg_val = std::max(0.0F, sg_raw[r]);
                    if (neg_excess > kEps && sg_val > kEps) {
                        const float take = std::min(neg_excess, sg_val);
                        sg_val -= take;
                        neg_excess -= take;
                    }
                    row_heights[gi.row + r] = std::max(row_heights[gi.row + r], sg_val);
                    if (!is_fixed_len(effective_max_len(model.rows[gi.row + r]), has_def_rows)) {
                        row_limits[gi.row + r] = std::max(row_limits[gi.row + r], row_heights[gi.row + r]);
                        row_lim_inf[gi.row + r] = false;
                    }
                }
            }
        }
        tree->boxes[gi.box].is_stretched_grid_item = saved_stretched;
        tree->boxes[gi.box].style.width = saved_iw1;
        tree->boxes[gi.box].style.min_width = saved_iminw1;
        tree->boxes[gi.box].style.max_width = saved_imaxw1;
        tree->boxes[gi.box].style.height = saved_ih;
        tree->boxes[gi.box].style.min_height = saved_iminh1;
        tree->boxes[gi.box].style.max_height = saved_imaxh1;
        if (!vert_wm) apply_replaced_grid_stretch_width(gi.box, pass1_w, j_align);
        const BoxRecord& done_ib = tree->boxes[gi.box];
        if (vert_wm && subgrid_binds_parent_cols && has_sg_child_m) {
            const float sg_cgap = sg_orth ? sg_child_m.row_gap : sg_child_m.col_gap;
            const float c_lo_chr = done_ib.padding.top + done_ib.border.top + done_ib.margin.top;
            const float c_hi_chr = done_ib.padding.bottom + done_ib.border.bottom + done_ib.margin.bottom;
            const float c_start_chr = p_col_rev_sg ? c_hi_chr : c_lo_chr;
            const float c_end_chr = p_col_rev_sg ? c_lo_chr : c_hi_chr;
            const bool same_col_order =
                (sg_orth ? sg_row_rev : sg_col_rev) == p_col_rev_sg;
            std::vector<float> sg_cw(gi.col_span, 0.0F);
            std::vector<bool> sg_c_has_item(gi.col_span, false);
            struct VertSpanC { size_t start; size_t span; float need; };
            std::vector<VertSpanC> v_spans;
            const auto child_res_it = tree->subgrid_overrides.find(gi.box);
            const bool has_child_res =
                (child_res_it != tree->subgrid_overrides.end() && child_res_it->second.has_resolved);
            const std::vector<float>* res_caxis =
                has_child_res
                    ? &(sg_orth ? child_res_it->second.resolved_row_heights
                                : child_res_it->second.resolved_col_widths)
                    : nullptr;
            if (res_caxis != nullptr && !res_caxis->empty()) {
                const size_t n_copy = std::min(gi.col_span, res_caxis->size());
                for (size_t li = 0U; li < n_copy; ++li) {
                    const size_t mapped_i = same_col_order ? li : (gi.col_span - 1U - li);
                    sg_cw[mapped_i] = (*res_caxis)[li];
                    if ((*res_caxis)[li] > kEps) sg_c_has_item[mapped_i] = true;
                }
            }
            for (const GridPlacedItem& sgi : sg_child_m.placed) {
                const size_t local_idx = sg_orth ? sgi.row : sgi.col;
                const size_t local_sp = sg_orth ? sgi.row_span : sgi.col_span;
                if (local_sp == 0U || local_idx >= gi.col_span) continue;
                const size_t cl_sp = std::min(local_sp, gi.col_span - local_idx);
                const size_t mapped_i = same_col_order ? local_idx : (gi.col_span - local_idx - cl_sp);
                for (size_t k = 0U; k < cl_sp; ++k) sg_c_has_item[mapped_i + k] = true;
                if (res_caxis != nullptr && !res_caxis->empty()) continue;
                const BoxRecord& sb = tree->boxes[sgi.box];
                const float sh = sb.border_box.height + sb.margin.top + sb.margin.bottom;
                if (cl_sp == 1U) {
                    sg_cw[mapped_i] = std::max(sg_cw[mapped_i], sh);
                } else {
                    const float half_d = (sg_cgap - model.col_gap) * kHalf;
                    float span_d = 0.0F;
                    if (mapped_i > 0U) span_d += half_d;
                    if (mapped_i + cl_sp < gi.col_span) span_d += half_d;
                    span_d -= (sg_cgap - model.col_gap) * static_cast<float>(cl_sp - 1U);
                    if (mapped_i == 0U) span_d += c_start_chr;
                    if (mapped_i + cl_sp == gi.col_span) span_d += c_end_chr;
                    v_spans.push_back(VertSpanC{gi.col + mapped_i, cl_sp, std::max(0.0F, sh + span_d)});
                }
            }
            for (size_t c = 0U; c < gi.col_span && (gi.col + c) < num_cols; ++c) {
                if (col_track_is_definite(gi.col + c)) continue;
                float add_c = sg_c_has_item[c]
                                  ? subgrid_edge_gap_delta(c, gi.col_span, sg_cgap, model.col_gap)
                                  : 0.0F;
                if (c == 0U) add_c += c_start_chr;
                if (c + 1U == gi.col_span) add_c += c_end_chr;
                const float need_c = std::max(0.0F, sg_cw[c] + add_c);
                if (need_c > col_widths[gi.col + c] + kEps) {
                    col_widths[gi.col + c] = need_c;
                    col_max[gi.col + c] = std::max(col_max[gi.col + c], need_c);
                    vert_cols_expanded = true;
                }
            }
            for (const VertSpanC& vs : v_spans) {
                float cur_sum = model.col_gap * static_cast<float>(vs.span > 1U ? vs.span - 1U : 0U);
                size_t flex_cnt = 0U;
                for (size_t c = vs.start; c < vs.start + vs.span && c < num_cols; ++c) {
                    cur_sum += col_widths[c];
                    if (!col_track_is_definite(c)) ++flex_cnt;
                }
                if (flex_cnt > 0U && vs.need > cur_sum + kEps) {
                    const float add_each = (vs.need - cur_sum) / static_cast<float>(flex_cnt);
                    for (size_t c = vs.start; c < vs.start + vs.span && c < num_cols; ++c) {
                        if (!col_track_is_definite(c)) {
                            col_widths[c] += add_each;
                            col_max[c] = std::max(col_max[c], col_widths[c]);
                        }
                    }
                    vert_cols_expanded = true;
                }
            }
        } else if (vert_wm) {
            const bool ov_il_clips =
                ((done_ib.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                  done_ib.style.overflow_y != GRAVITY_OVERFLOW_CLIP)) ||
                (iex != nullptr &&
                 iex->overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                 iex->overflow_y != GRAVITY_OVERFLOW_CLIP);
            const float min_il_clip_floor =
                done_ib.padding.top + done_ib.padding.bottom + done_ib.border.top +
                done_ib.border.bottom + done_ib.margin.top + done_ib.margin.bottom;
            float need_il = done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom;
            const bool unspec_min_il =
                (done_ib.style.min_height.unit == GRAVITY_LEN_AUTO ||
                 done_ib.style.min_height.unit == GRAVITY_LEN_NONE ||
                 iex == nullptr || !iex->has_explicit_min_height);
            const bool min_il_pct =
                (iex != nullptr && iex->has_explicit_min_height && is_pct_len(done_ib.style.min_height));
            const bool cap_il_pct =
                (is_pct_len(done_ib.style.height) || is_pct_len(done_ib.style.max_height));
            bool cyclic_col = false;
            for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                if (!col_track_is_definite(c)) { cyclic_col = true; break; }
            }
            const bool auto_il_rep_pct_max =
                (has_def_cols && done_ib.has_intrinsic_hint && unspec_min_il &&
                 (done_ib.style.height.unit == GRAVITY_LEN_AUTO ||
                  done_ib.style.height.unit == GRAVITY_LEN_NONE) &&
                 is_pct_len(done_ib.style.max_height));
            const float raw_need_il = need_il;
            if (cyclic_col &&
                ((has_def_cols && ov_il_clips && unspec_min_il && item_auto_h) ||
                 (min_il_pct && cap_il_pct) || auto_il_rep_pct_max)) {
                need_il = min_il_clip_floor;
            } else if (unspec_min_il && item_auto_h && cyclic_col) {
                bool all_fixed_cmax = true;
                float fixed_cmax_sum = 0.0F;
                size_t act_csp = 0U;
                for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                    if (col_collapsed[c]) continue;
                    const GravityCssLength cmx = effective_max_len(model.cols[c]);
                    if (!is_fixed_len(cmx, has_def_cols)) {
                        all_fixed_cmax = false;
                        break;
                    }
                    fixed_cmax_sum += std::max(0.0F, resolve_length_px(cmx, col_avail, 0.0F));
                    ++act_csp;
                }
                if (all_fixed_cmax && act_csp > 0U) {
                    fixed_cmax_sum += model.col_gap * static_cast<float>(act_csp - 1U);
                    need_il = std::min(need_il, std::max(min_il_clip_floor, fixed_cmax_sum));
                }
            }
            if (gi.col_span == 1U && !col_track_is_definite(gi.col)) {
                if (auto_il_rep_pct_max && cyclic_col) {
                    col_max[gi.col] = std::max(col_max[gi.col], raw_need_il);
                    col_lim_inf[gi.col] = false;
                }
                if (need_il > col_widths[gi.col] + kEps) {
                    col_widths[gi.col] = need_il;
                    if (!is_fixed_len(effective_max_len(model.cols[gi.col]), has_def_cols)) {
                        col_max[gi.col] = std::max(col_max[gi.col], need_il);
                    }
                    vert_cols_expanded = true;
                }
            } else if (gi.col_span > 1U) {
                float cur_sum = model.col_gap * static_cast<float>(gi.col_span > 1U ? gi.col_span - 1U : 0U);
                size_t flex_cnt = 0U;
                for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                    cur_sum += col_widths[c];
                    if (!col_track_is_definite(c)) ++flex_cnt;
                }
                if (flex_cnt > 0U && need_il > cur_sum + kEps) {
                    const float add_each = (need_il - cur_sum) / static_cast<float>(flex_cnt);
                    for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
                        if (!col_track_is_definite(c)) {
                            col_widths[c] += add_each;
                            if (!is_fixed_len(effective_max_len(model.cols[c]), has_def_cols)) {
                                col_max[c] = std::max(col_max[c], col_widths[c]);
                            }
                        }
                    }
                    vert_cols_expanded = true;
                }
            }
        }
        const bool ov_blk_clips =
            vert_wm
                ? ((done_ib.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                    done_ib.style.overflow_x != GRAVITY_OVERFLOW_CLIP) ||
                   (iex != nullptr &&
                    iex->overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                    iex->overflow_x != GRAVITY_OVERFLOW_CLIP))
                : ((done_ib.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                    done_ib.style.overflow_y != GRAVITY_OVERFLOW_CLIP) ||
                   (iex != nullptr &&
                    iex->overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                    iex->overflow_y != GRAVITY_OVERFLOW_CLIP));
        const float min_blk_clip_floor =
            vert_wm
                ? (done_ib.padding.left + done_ib.padding.right + done_ib.border.left +
                   done_ib.border.right + done_ib.margin.left + done_ib.margin.right)
                : (done_ib.padding.top + done_ib.padding.bottom + done_ib.border.top +
                   done_ib.border.bottom + done_ib.margin.top + done_ib.margin.bottom);
        float need_blk = vert_wm
                             ? (done_ib.border_box.width + done_ib.margin.left + done_ib.margin.right)
                             : (done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom);
        const bool unspec_min_blk =
            vert_wm
                ? (done_ib.style.min_width.unit == GRAVITY_LEN_AUTO ||
                   done_ib.style.min_width.unit == GRAVITY_LEN_NONE ||
                   iex == nullptr || !iex->has_explicit_min_width)
                : (done_ib.style.min_height.unit == GRAVITY_LEN_AUTO ||
                   done_ib.style.min_height.unit == GRAVITY_LEN_NONE ||
                   iex == nullptr || !iex->has_explicit_min_height);
        const bool item_auto_blk = vert_wm ? item_auto_w : item_auto_h;
        const bool min_blk_pct =
            vert_wm ? (iex != nullptr && iex->has_explicit_min_width && is_pct_len(done_ib.style.min_width))
                    : (iex != nullptr && iex->has_explicit_min_height && is_pct_len(done_ib.style.min_height));
        const bool cap_blk_pct =
            vert_wm ? (is_pct_len(done_ib.style.width) || is_pct_len(done_ib.style.max_width))
                    : (is_pct_len(done_ib.style.height) || is_pct_len(done_ib.style.max_height));
        bool cyclic_row = false;
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
            if (!row_track_is_definite(r)) cyclic_row = true;
        }
        bool cyclic_min_pct_zero = false;
        if (cyclic_row && has_def_rows && ov_blk_clips && unspec_min_blk && item_auto_blk) {
            need_blk = min_blk_clip_floor;
        } else if (cyclic_row && min_blk_pct && (item_auto_blk || cap_blk_pct)) {
            cyclic_min_pct_zero = true;
        } else if (unspec_min_blk && item_auto_blk && cyclic_row) {
            bool all_fixed_row_max = true;
            float fixed_rmax_sum = 0.0F;
            size_t act_rsp = 0U;
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                if (row_collapsed[r]) continue;
                const GravityCssLength rmx = effective_max_len(model.rows[r]);
                if (!is_fixed_len(rmx, has_def_rows)) {
                    all_fixed_row_max = false;
                    break;
                }
                fixed_rmax_sum += std::max(0.0F, resolve_length_px(rmx, block_avail, 0.0F));
                ++act_rsp;
            }
            if (all_fixed_row_max && act_rsp > 0U) {
                fixed_rmax_sum += model.row_gap * static_cast<float>(act_rsp - 1U);
                need_blk = std::min(need_blk, std::max(min_blk_clip_floor, fixed_rmax_sum));
            }
        }
        const bool item_vert_fc = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
        float item_min_blk = cyclic_min_pct_zero ? min_blk_clip_floor : need_blk;
        bool spans_clamped_auto_row = false;
        for (size_t rr = gi.row; rr < gi.row + gi.row_span && rr < num_rows; ++rr) {
            if (row_collapsed[rr]) continue;
            const GridTrackSpec& rtr = model.rows[rr];
            if (is_fit_content_track(rtr) || is_fr_track(rtr) ||
                effective_min_len(rtr).unit == GRAVITY_LEN_AUTO) {
                spans_clamped_auto_row = true;
                break;
            }
        }
        if (!unspec_min_blk && item_auto_blk && spans_clamped_auto_row) {
            /* CSS Grid L2 §6.6 / §11.5: explicit min-block-size (e.g. min-height: 0) overrides
             * the automatic minimum size contribution so fit-content()/minmax() can clamp growth. */
            const GravityCssLength& mlen = vert_wm ? done_ib.style.min_width : done_ib.style.min_height;
            const bool is_def_min = (mlen.unit == GRAVITY_LEN_PX || mlen.unit == GRAVITY_LEN_EM ||
                                     mlen.unit == GRAVITY_LEN_REM || mlen.unit == GRAVITY_LEN_VW ||
                                     mlen.unit == GRAVITY_LEN_VH ||
                                     (mlen.unit == GRAVITY_LEN_CALC && mlen.percent == 0.0F));
            if (is_def_min) {
                const float exp_min_px = std::max(
                    0.0F, resolve_box_prop_px(tree, gi.box, vert_wm ? "min-width" : "min-height",
                                              mlen, has_def_rows ? block_avail : 0.0F, 0.0F));
                const bool min_bb = (done_ib.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                const float blk_pad_brd =
                    vert_wm ? (done_ib.padding.left + done_ib.padding.right +
                               done_ib.border.left + done_ib.border.right)
                            : (done_ib.padding.top + done_ib.padding.bottom +
                               done_ib.border.top + done_ib.border.bottom);
                const float blk_mrg =
                    vert_wm ? (done_ib.margin.left + done_ib.margin.right)
                            : (done_ib.margin.top + done_ib.margin.bottom);
                const float eff_min_border = min_bb ? std::max(blk_pad_brd, exp_min_px)
                                                    : (exp_min_px + blk_pad_brd);
                item_min_blk = std::min(need_blk, eff_min_border + blk_mrg);
            }
        }
        if (unspec_min_blk && item_auto_blk && !ov_blk_clips && !vert_wm && item_vert_fc) {
            float max_w = 0.0F;
            bool found_text_word = false;
            std::vector<GravityBoxId> bstk{gi.box};
            while (!bstk.empty()) {
                const GravityBoxId bid = bstk.back();
                bstk.pop_back();
                const BoxRecord& cur_b = tree->boxes[bid];
                if (cur_b.kind == GRAVITY_BOX_TEXT && !cur_b.text.empty()) {
                    const GravityComputedStyleExt* tex = box_ext(tree, bid);
                    const float tls = tex != nullptr ? tex->letter_spacing_px : 0.0F;
                    const float tws = tex != nullptr ? tex->word_spacing_px : 0.0F;
                    const bool tna = font_is_explicit_non_ahem(tex);
                    size_t ti = 0U;
                    while (ti < cur_b.text.size()) {
                        while (ti < cur_b.text.size() &&
                               std::isspace(static_cast<unsigned char>(cur_b.text[ti]))) {
                            ++ti;
                        }
                        const size_t s = ti;
                        while (ti < cur_b.text.size() &&
                               !std::isspace(static_cast<unsigned char>(cur_b.text[ti]))) {
                            ++ti;
                        }
                        if (ti > s) {
                            const float ww = measure_text(
                                opts, std::string_view(cur_b.text.data() + s, ti - s),
                                cur_b.style.font_size_px, cur_b.style.font_weight, tls, tws, tna, 0.0F, tex)
                                .width_px;
                            max_w = std::max(max_w, ww);
                            found_text_word = true;
                        }
                    }
                } else if (bid != gi.box && cur_b.style.height.unit == GRAVITY_LEN_PX) {
                    max_w = std::max(max_w, std::max(0.0F, cur_b.style.height.value));
                }
                for (GravityBoxId ch = cur_b.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    bstk.push_back(ch);
                }
            }
            if (found_text_word || max_w > kEps) {
                item_min_blk = std::min(need_blk, std::max(min_blk_clip_floor, min_blk_clip_floor + max_w));
            }
        }
        if (subgrid_binds_parent_rows && !rows_def && has_sg_child_m) {
            /* Per-track and spanning subgrid contributions already applied above. */
        } else if (is_auto_gl_row_item(gi)) {
            /* CSS Grid Lanes L3 §4.1: auto-placed items act as virtual items in every
             * contiguous non-collapsed row track window during track sizing. */
            const size_t sp = std::min(std::max<size_t>(1U, gi.row_span), num_rows);
            for (size_t sr = 0U; sr + sp <= num_rows; ++sr) {
                bool any_row_collapsed = false;
                for (size_t k = sr; k < sr + sp; ++k) {
                    if (row_collapsed[k]) { any_row_collapsed = true; break; }
                }
                if (any_row_collapsed) continue;
                if (sp == 1U) {
                    if (!row_track_is_definite(sr)) {
                        const GridTrackSpec& rtr = model.rows[sr];
                        if (is_fr_track(rtr)) {
                            row_span_items.push_back(GridIntrinsicSpanItem{
                                sr, 1U, item_min_blk, item_min_blk, need_blk,
                                unspec_min_blk && item_auto_blk});
                        } else {
                            const GravityCssLength rmn = effective_min_len(rtr);
                            if (!is_fixed_len(rmn, has_def_rows)) {
                                float add_base = item_min_blk;
                                if (rmn.unit == GRAVITY_LEN_MAX_CONTENT) add_base = need_blk;
                                row_heights[sr] = std::max(row_heights[sr], add_base);
                            }
                            row_span1_mc[sr] = std::max(
                                row_span1_mc[sr], cyclic_min_pct_zero ? need_blk : item_min_blk);
                            row_span1_mxc[sr] = std::max(row_span1_mxc[sr], need_blk);
                            row_has_span1[sr] = true;
                        }
                    }
                } else {
                    row_span_items.push_back(GridIntrinsicSpanItem{
                        sr, sp, item_min_blk, item_min_blk, need_blk,
                        unspec_min_blk && item_auto_blk});
                }
            }
        } else if (gi.row_span == 1U) {
            if (!row_collapsed[gi.row] && !row_track_is_definite(gi.row)) {
                const GridTrackSpec& rtr = model.rows[gi.row];
                if (is_fr_track(rtr)) {
                    row_span_items.push_back(GridIntrinsicSpanItem{
                        gi.row, 1U, item_min_blk, item_min_blk, need_blk,
                        unspec_min_blk && item_auto_blk});
                } else {
                    const GravityCssLength rmn = effective_min_len(rtr);
                    const bool indef_mn_pct =
                        (!has_def_rows && (rmn.unit == GRAVITY_LEN_PERCENT || rmn.unit == GRAVITY_LEN_CALC));
                    if (!is_fixed_len(rmn, has_def_rows)) {
                        float add_base = item_min_blk;
                        if (rmn.unit == GRAVITY_LEN_MAX_CONTENT) {
                            add_base = need_blk;
                        } else if (rmn.unit == GRAVITY_LEN_MIN_CONTENT) {
                            add_base = item_min_blk;
                        } else if (rmn.unit == GRAVITY_LEN_AUTO || indef_mn_pct) {
                            add_base = item_min_blk;
                        }
                        row_heights[gi.row] = std::max(row_heights[gi.row], add_base);
                    }
                    row_span1_mc[gi.row] = std::max(
                        row_span1_mc[gi.row], cyclic_min_pct_zero ? need_blk : item_min_blk);
                    row_span1_mxc[gi.row] = std::max(row_span1_mxc[gi.row], need_blk);
                    row_has_span1[gi.row] = true;
                }
            }
        } else {
            row_span_items.push_back(GridIntrinsicSpanItem{
                gi.row, gi.row_span, item_min_blk, item_min_blk, need_blk,
                unspec_min_blk && item_auto_blk});
        }
    }
    if (vert_wm || vert_cols_expanded) {
        resolve_col_distribution(true);
        finalize_col_positions(col_x);
        if (vert_wm && has_def_cols) {
            for (const GridPlacedItem& gi : model.placed) {
                if (gi.row_span != 1U || row_collapsed[gi.row] || row_track_is_definite(gi.row)) continue;
                const BoxRecord& gb = tree->boxes[gi.box];
                if (!gb.has_intrinsic_hint || gb.intrinsic_hint_w <= 0.0F || gb.intrinsic_hint_h <= 0.0F) continue;
                const bool h_auto = (gb.style.height.unit == GRAVITY_LEN_AUTO ||
                                     gb.style.height.unit == GRAVITY_LEN_NONE);
                const bool w_auto = (gb.style.width.unit == GRAVITY_LEN_AUTO ||
                                     gb.style.width.unit == GRAVITY_LEN_NONE);
                if (!h_auto || !w_auto || !is_pct_len(gb.style.max_height)) continue;
                const float resolved_col_h = span_width_cols(gi.col, gi.col_span);
                if (resolved_col_h <= kEps) continue;
                const float max_h_px = std::max(
                    0.0F, resolve_box_prop_px(tree, gi.box, "max-height", gb.style.max_height,
                                              resolved_col_h, gb.intrinsic_hint_h));
                const float eff_h = std::min(gb.intrinsic_hint_h, max_h_px);
                const float ar = gb.intrinsic_hint_w / gb.intrinsic_hint_h;
                const float target_w =
                    eff_h * ar + gb.padding.left + gb.padding.right +
                    gb.border.left + gb.border.right + gb.margin.left + gb.margin.right;
                if (target_w + kEps < gb.border_box.width + gb.margin.left + gb.margin.right) {
                    const float old_outer_w = gb.border_box.width + gb.margin.left + gb.margin.right;
                    if (std::fabs(row_heights[gi.row] - old_outer_w) <= kEps) {
                        row_heights[gi.row] = target_w;
                    }
                    if (std::fabs(row_span1_mc[gi.row] - old_outer_w) <= kEps) {
                        row_span1_mc[gi.row] = target_w;
                    }
                    if (std::fabs(row_span1_mxc[gi.row] - old_outer_w) <= kEps) {
                        row_span1_mxc[gi.row] = target_w;
                    }
                }
            }
        }
    }
    for (size_t r = 0U; r < num_rows; ++r) {
        if (row_collapsed[r] || track_fr(model.rows[r]) > 0.0F) continue;
        const GridTrackSpec& rtr = model.rows[r];
        const GravityCssLength rmx = effective_max_len(rtr);
        if (!is_fixed_len(rmx, has_def_rows) && row_has_span1[r]) {
            const bool indef_mx_pct =
                (!has_def_rows && (rmx.unit == GRAVITY_LEN_PERCENT || rmx.unit == GRAVITY_LEN_CALC));
            float intr_lim = row_limits[r];
            if (rmx.unit == GRAVITY_LEN_MIN_CONTENT) {
                intr_lim = std::max(intr_lim, row_span1_mc[r]);
            } else if (rmx.unit == GRAVITY_LEN_MAX_CONTENT || rmx.unit == GRAVITY_LEN_AUTO || indef_mx_pct) {
                intr_lim = std::max(intr_lim, std::min(row_span1_mxc[r], row_fc_cap[r]));
            }
            row_limits[r] = std::max(row_heights[r], intr_lim);
            row_lim_inf[r] = false;
        }
        if (!row_lim_inf[r] && row_limits[r] < row_heights[r]) {
            row_limits[r] = row_heights[r];
        }
    }
    const std::vector<bool> row_init_lim_inf = row_lim_inf;
    for (size_t r = 0U; r < num_rows; ++r) {
        row_unspanned_floor[r] =
            row_lim_inf[r] ? row_heights[r] : std::max(row_heights[r], row_limits[r]);
    }
    run_intrinsic_span_batches(model.rows, row_collapsed, row_fc_cap, row_init_lim_inf, has_def_rows,
                               model.row_gap, row_span_items, row_heights, row_limits, row_lim_inf);

    /* CSS Grid §11.6: Maximize row tracks up to their resolved growth limits */
    if (!has_def_rows) {
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r] || track_fr(model.rows[r]) > 0.0F) continue;
            if (!row_lim_inf[r] && row_limits[r] > row_heights[r] + kEps) {
                row_heights[r] = row_limits[r];
            }
        }
    } else if (num_rows > 0U) {
        float used_r_sum = model.row_gap * static_cast<float>(active_row_gaps);
        for (size_t r = 0U; r < num_rows; ++r) {
            if (!row_collapsed[r]) used_r_sum += row_heights[r];
        }
        float avail_r_expand = std::max(0.0F, block_avail - used_r_sum);
        while (avail_r_expand > kEps) {
            size_t grow_cnt = 0U;
            float min_headroom = kInfinitySize;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (!row_collapsed[r] && !row_lim_inf[r] && row_limits[r] > row_heights[r] + kEps) {
                    ++grow_cnt;
                    min_headroom = std::min(min_headroom, row_limits[r] - row_heights[r]);
                }
            }
            if (grow_cnt == 0U) break;
            const float step = std::min(min_headroom, avail_r_expand / static_cast<float>(grow_cnt));
            if (step <= kEps) break;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (!row_collapsed[r] && !row_lim_inf[r] && row_limits[r] > row_heights[r] + kEps) {
                    const float add = std::min(step, row_limits[r] - row_heights[r]);
                    row_heights[r] += add;
                    avail_r_expand -= add;
                }
            }
        }
    }

    /* CSS Grid §11.7: Expand indefinite-block-size fr rows using max(track_size / fr),
     * bounded by definite container min-height / max-height when free space is indefinite. */
    if (!has_def_rows && num_rows > 0U) {
        float used_fr_row = 0.0F;
        float sum_fr_row = 0.0F;
        float non_fr_row_h = model.row_gap * static_cast<float>(active_row_gaps);
        bool has_any_fr_row = false;
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            const float fw = track_fr(model.rows[r]);
            if (fw > kEps) {
                has_any_fr_row = true;
                sum_fr_row += fw;
                /* CSS Grid L2 §11.7.1: treat flex factor < 1 as 1 when finding hypothetical fr size. */
                used_fr_row = std::max(used_fr_row, row_heights[r] / std::max(1.0F, fw));
            } else {
                non_fr_row_h += row_heights[r];
            }
        }
        if (has_any_fr_row) {
            for (const GridPlacedItem& gi : model.placed) {
                if (gi.row_span == 1U) {
                    if (gi.row >= num_rows || row_collapsed[gi.row]) continue;
                    const float fw = track_fr(model.rows[gi.row]);
                    if (fw <= kEps) continue;
                    const BoxRecord& done_ib = tree->boxes[gi.box];
                    const float need_h = vert_wm
                                             ? (done_ib.border_box.width + done_ib.margin.left + done_ib.margin.right)
                                             : (done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom);
                    used_fr_row = std::max(used_fr_row, need_h / std::max(1.0F, fw));
                    continue;
                }
                const BoxRecord& done_ib = tree->boxes[gi.box];
                const float need_h = vert_wm
                                         ? (done_ib.border_box.width + done_ib.margin.left + done_ib.margin.right)
                                         : (done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom);
                float non_fr_sum = model.row_gap * static_cast<float>(gi.row_span - 1U);
                float span_fr = 0.0F;
                for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                    if (row_collapsed[r]) continue;
                    const float fw = track_fr(model.rows[r]);
                    if (fw > kEps) span_fr += fw;
                    else non_fr_sum += row_heights[r];
                }
                if (span_fr > kEps) {
                    used_fr_row = std::max(used_fr_row, std::max(0.0F, need_h - non_fr_sum) / span_fr);
                }
            }
            const GravityCssLength& c_min_blk = vert_wm ? cbox.style.min_width : cbox.style.min_height;
            const GravityCssLength& c_max_blk = vert_wm ? cbox.style.max_width : cbox.style.max_height;
            const bool c_is_bb = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            const GravityEdgeSizes c_pad_fr = resolve_edges_px(cbox.style.padding, content_width);
            const GravityEdgeSizes c_brd_fr = resolve_edges_px(cbox.style.border_width, content_width);
            const float v_chr_fr = c_is_bb
                                       ? (vert_wm ? (c_pad_fr.left + c_pad_fr.right + c_brd_fr.left + c_brd_fr.right)
                                                  : (c_pad_fr.top + c_pad_fr.bottom + c_brd_fr.top + c_brd_fr.bottom))
                                       : 0.0F;
            const float pct_cb_blk = vert_wm ? content_width : resolve_parent_definite_height_px(tree, cbox);
            const bool has_cmin = is_resolvable_grid_bound_len(c_min_blk, pct_cb_blk);
            const bool has_cmax = is_resolvable_grid_bound_len(c_max_blk, pct_cb_blk);
            float cmin_px = 0.0F;
            float cmax_px = kInfinitySize;
            if (has_cmin) {
                cmin_px = std::max(0.0F, resolve_box_prop_px(tree, container,
                                                             vert_wm ? "min-width" : "min-height",
                                                             c_min_blk, pct_cb_blk, 0.0F) - v_chr_fr);
            }
            if (has_cmax) {
                cmax_px = std::max(0.0F, resolve_box_prop_px(tree, container,
                                                             vert_wm ? "max-width" : "max-height",
                                                             c_max_blk, pct_cb_blk, 0.0F) - v_chr_fr);
            }
            if (has_cmin && has_cmax && cmin_px > cmax_px) cmax_px = cmin_px;
            if (has_cmin && non_fr_row_h + sum_fr_row * used_fr_row < cmin_px - kEps) {
                used_fr_row = std::max(0.0F, find_grid_fr_size(
                    model.rows, row_collapsed, row_heights, model.row_gap, active_row_gaps, cmin_px));
            }
            if (has_cmax && non_fr_row_h + sum_fr_row * used_fr_row > cmax_px + kEps) {
                used_fr_row = find_grid_fr_size(
                    model.rows, row_collapsed, row_heights, model.row_gap, active_row_gaps, cmax_px);
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (row_collapsed[r]) continue;
                    const float fw = track_fr(model.rows[r]);
                    if (fw > kEps) row_heights[r] = std::max(row_heights[r], fw * used_fr_row);
                }
                sum_fr_row = 0.0F;
            }
            if (sum_fr_row > 0.0F) {
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (row_collapsed[r]) continue;
                    const float fw = track_fr(model.rows[r]);
                    if (fw > kEps) row_heights[r] = std::max(row_heights[r], fw * used_fr_row);
                }
            }
        }
    }

    /* CSS Grid L2 §11.8 / §7.2.2: compute definite min/max-block-size before resolving
     * indefinite-container percentage rows so clamped intrinsic height provides the basis. */
    float stretch_min_blk_h = 0.0F;
    bool has_stretch_max_blk_h = false;
    float stretch_max_blk_h = 0.0F;
    if (!has_def_rows) {
        const GravityCssLength c_min_blk = vert_wm ? cbox.style.min_width : cbox.style.min_height;
        const GravityCssLength c_max_blk = vert_wm ? cbox.style.max_width : cbox.style.max_height;
        const float pct_cb_m = vert_wm ? content_width : resolve_parent_definite_height_px(tree, cbox);
        const GravityEdgeSizes c_pad_m = resolve_edges_px(cbox.style.padding, content_width);
        const GravityEdgeSizes c_brd_m = resolve_edges_px(cbox.style.border_width, content_width);
        const float blk_chr = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? (vert_wm ? (c_pad_m.left + c_pad_m.right + c_brd_m.left + c_brd_m.right)
                                             : (c_pad_m.top + c_pad_m.bottom + c_brd_m.top + c_brd_m.bottom))
                                  : 0.0F;
        if (is_resolvable_grid_bound_len(c_min_blk, pct_cb_m)) {
            stretch_min_blk_h = std::max(
                0.0F, resolve_box_prop_px(tree, container, vert_wm ? "min-width" : "min-height",
                                          c_min_blk, pct_cb_m, 0.0F) - blk_chr);
        }
        if (is_resolvable_grid_bound_len(c_max_blk, pct_cb_m)) {
            has_stretch_max_blk_h = true;
            stretch_max_blk_h = std::max(
                0.0F, resolve_box_prop_px(tree, container, vert_wm ? "max-width" : "max-height",
                                          c_max_blk, pct_cb_m, 0.0F) - blk_chr);
        }
    }

    float indef_resolved_total_h = -1.0F;
    if (!has_def_rows && num_rows > 0U) {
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
            float est_h = model.row_gap * static_cast<float>(active_row_gaps);
            for (const float rh : row_heights) est_h += rh;
            if (has_stretch_max_blk_h) est_h = std::min(est_h, stretch_max_blk_h);
            est_h = std::max(est_h, stretch_min_blk_h);
            if (est_h > 0.0F) {
                indef_resolved_total_h = est_h;
                for (size_t r = 0U; r < num_rows; ++r) {
                    const GridTrackSpec& tr = model.rows[r];
                    if (!row_collapsed[r] && !tr.is_minmax &&
                        (tr.min_len.unit == GRAVITY_LEN_PERCENT || tr.min_len.unit == GRAVITY_LEN_CALC)) {
                        row_heights[r] = eval_track_min_px(tr, est_h, 0.0F, 0.0F);
                    }
                }
                for (const GridPlacedItem& gi : model.placed) {
                    if (gi.row_span <= 1U) continue;
                    const BoxRecord& done_ib = tree->boxes[gi.box];
                    const float need_h = vert_wm
                                             ? (done_ib.border_box.width + done_ib.margin.left + done_ib.margin.right)
                                             : (done_ib.border_box.height + done_ib.margin.top + done_ib.margin.bottom);
                    float spanned_h = model.row_gap * static_cast<float>(gi.row_span - 1U);
                    size_t nonpct_cnt = 0U;
                    for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                        if (row_collapsed[r]) continue;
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
                            if (!row_collapsed[r] && !row_track_is_definite(r) &&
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
        (!has_def_rows &&
         (cbox.style.row_gap.unit == GRAVITY_LEN_PERCENT || cbox.style.row_gap.unit == GRAVITY_LEN_CALC));
    float rows_only_h = 0.0F;
    for (const float rh : row_heights) rows_only_h += rh;
    const float indef_base_gap_sum = indef_pct_row_gap
        ? (resolve_box_prop_px(tree, container, "row-gap", cbox.style.row_gap, 0.0F, 0.0F) *
           static_cast<float>(active_row_gaps))
        : 0.0F;
    float indef_resolved_h = rows_only_h + indef_base_gap_sum;
    if (indef_pct_row_gap && !vert_wm) {
        const GravityEdgeSizes c_pad_g = resolve_edges_px(cbox.style.padding, content_width);
        const GravityEdgeSizes c_brd_g = resolve_edges_px(cbox.style.border_width, content_width);
        const float v_chr_g = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? (c_pad_g.top + c_pad_g.bottom + c_brd_g.top + c_brd_g.bottom)
                                  : 0.0F;
        if (cbox.style.max_height.unit != GRAVITY_LEN_NONE && cbox.style.max_height.unit != GRAVITY_LEN_AUTO &&
            !is_pct_len(cbox.style.max_height)) {
            const float mxh =
                resolve_box_prop_px(tree, container, "max-height", cbox.style.max_height, 0.0F, 0.0F);
            indef_resolved_h = std::min(indef_resolved_h, std::max(0.0F, mxh - v_chr_g));
        }
        if (cbox.style.min_height.unit != GRAVITY_LEN_NONE && cbox.style.min_height.unit != GRAVITY_LEN_AUTO &&
            !is_pct_len(cbox.style.min_height)) {
            const float mnh =
                resolve_box_prop_px(tree, container, "min-height", cbox.style.min_height, 0.0F, 0.0F);
            indef_resolved_h = std::max(indef_resolved_h, std::max(0.0F, mnh - v_chr_g));
        }
    }
    if (indef_pct_row_gap) {
        model.row_gap = resolve_box_prop_px(tree, container, "row-gap", cbox.style.row_gap,
                                            indef_resolved_h, 0.0F);
    }

    /* Distribute fr rows using CSS Grid L2 §11.7.1 iterative freeze when block-axis size is definite */
    if (has_def_rows && num_rows > 0U) {
        const float px_per_fr_row = find_grid_fr_size(
            model.rows, row_collapsed, row_heights, model.row_gap, active_row_gaps, block_avail);
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            const float fw = track_fr(model.rows[r]);
            if (fw > 0.0F) row_heights[r] = std::max(row_heights[r], fw * px_per_fr_row);
        }
    }

    float total_tracks_h = indef_pct_row_gap
        ? indef_resolved_h
        : (model.row_gap * static_cast<float>(active_row_gaps) + rows_only_h);
    if (!indef_pct_row_gap && has_def_rows) {
        total_tracks_h = model.row_gap * static_cast<float>(active_row_gaps);
        for (const float rh : row_heights) total_tracks_h += rh;
    }

    float extra_row_start = 0.0F;
    float extra_row_step = model.row_gap;
    const bool align_normal_or_stretch =
        (cbox.style.align_content == GRAVITY_ALIGN_STRETCH) ||
        (cex != nullptr && (cex->align_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U);
    const bool has_target_row_stretch_h =
        has_def_rows || (indef_resolved_total_h > 0.0F) || (stretch_min_blk_h > total_tracks_h + kEps);
    const float target_row_total_h =
        has_def_rows ? block_avail : std::max(indef_resolved_total_h, stretch_min_blk_h);
    std::vector<float> row_pre_stretch_h = row_heights;
    std::vector<bool> row_was_stretched(num_rows, false);
    float row_stretch_add_each = 0.0F;
    if (has_target_row_stretch_h && target_row_total_h > total_tracks_h && active_row_cnt > 0U &&
        align_normal_or_stretch) {
        size_t stretch_row_cnt = 0U;
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            const bool pct_r = (model.rows[r].min_len.unit == GRAVITY_LEN_PERCENT ||
                                model.rows[r].min_len.unit == GRAVITY_LEN_CALC);
            if (track_fr(model.rows[r]) <= 0.0F && model.rows[r].max_len.unit == GRAVITY_LEN_AUTO &&
                (!pct_r || has_def_rows)) {
                ++stretch_row_cnt;
            }
        }
        if (stretch_row_cnt > 0U) {
            const float add_r =
                (target_row_total_h - total_tracks_h) / static_cast<float>(stretch_row_cnt);
            row_stretch_add_each = add_r;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (row_collapsed[r]) continue;
                const bool pct_r = (model.rows[r].min_len.unit == GRAVITY_LEN_PERCENT ||
                                    model.rows[r].min_len.unit == GRAVITY_LEN_CALC);
                if (track_fr(model.rows[r]) <= 0.0F &&
                    model.rows[r].max_len.unit == GRAVITY_LEN_AUTO &&
                    (!pct_r || has_def_rows)) {
                    row_heights[r] += add_r;
                    row_was_stretched[r] = true;
                }
            }
        }
    } else if (!align_normal_or_stretch && active_row_cnt > 0U &&
               (has_def_rows || indef_resolved_total_h > 0.0F ||
                (!vert_wm &&
                 (cbox.style.max_height.unit == GRAVITY_LEN_PX ||
                  cbox.style.min_height.unit == GRAVITY_LEN_PX)))) {
        float eff_align_blk = has_def_rows ? block_avail : indef_resolved_total_h;
        bool has_eff_blk_bound = has_def_rows || (indef_resolved_total_h > 0.0F);
        if (!has_eff_blk_bound && !vert_wm) {
            const float v_chr = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                    ? (cbox.padding.top + cbox.padding.bottom +
                                       cbox.border.top + cbox.border.bottom)
                                    : 0.0F;
            if (cbox.style.max_height.unit == GRAVITY_LEN_PX) {
                const float mx_h = std::max(0.0F, cbox.style.max_height.value - v_chr);
                if (mx_h < total_tracks_h - kEps) {
                    eff_align_blk = mx_h;
                    has_eff_blk_bound = true;
                }
            }
            if (!has_eff_blk_bound && cbox.style.min_height.unit == GRAVITY_LEN_PX) {
                const float mn_h = std::max(0.0F, cbox.style.min_height.value - v_chr);
                if (mn_h > total_tracks_h + kEps) {
                    eff_align_blk = mn_h;
                    has_eff_blk_bound = true;
                }
            }
        }
        if (has_eff_blk_bound && std::fabs(eff_align_blk - total_tracks_h) > kEps) {
            const uint8_t ac_fl = (cex != nullptr) ? cex->align_content_flags : 0U;
            const bool ac_safe = ((ac_fl & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
            const bool r_rev = vert_wm && is_vertical_rl_order(c_wm);
            GravityCssAlign eff_ac = cbox.style.align_content;
            if ((ac_fl & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U) {
                if (!vert_wm) {
                    eff_ac = GRAVITY_ALIGN_FLEX_START;
                } else if (r_rev) {
                    eff_ac = mirror_align_for_reverse(eff_ac, true);
                }
            }
            compute_just_offsets(eff_ac, ac_safe, eff_align_blk - total_tracks_h, active_row_cnt,
                                 model.row_gap, extra_row_start, extra_row_step);
        }
    }

    const bool row_rev = vert_wm && is_vertical_rl_order(c_wm);
    std::vector<float> row_y(num_rows, (vert_wm ? cbox.content_box.x : cbox.content_box.y) + extra_row_start);
    auto recompute_row_y = [&]() noexcept {
        if (num_rows == 0U) return;
        const float origin_r = vert_wm ? cbox.content_box.x : cbox.content_box.y;
        if (model.has_subgrid_row_offsets && model.subgrid_row_offsets.size() == num_rows) {
            for (size_t r = 0U; r < num_rows; ++r) {
                row_y[r] = origin_r + model.subgrid_row_offsets[r];
            }
            return;
        }
        if (row_rev) {
            float rev_span = 0.0F;
            if (has_def_rows) {
                rev_span = block_avail;
            } else {
                size_t act_r = 0U;
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (row_collapsed[r]) continue;
                    rev_span += row_heights[r];
                    ++act_r;
                }
                if (act_r > 1U) rev_span += model.row_gap * static_cast<float>(act_r - 1U);
            }
            float cur = origin_r + rev_span - extra_row_start;
            bool prev_act = false;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (row_collapsed[r]) {
                    row_y[r] = cur;
                } else {
                    if (prev_act) cur -= extra_row_step;
                    cur -= row_heights[r];
                    row_y[r] = cur;
                    prev_act = true;
                }
            }
        } else {
            float cur = origin_r + extra_row_start;
            bool prev_act = false;
            for (size_t r = 0U; r < num_rows; ++r) {
                if (row_collapsed[r]) {
                    row_y[r] = cur;
                } else {
                    if (prev_act) cur += extra_row_step;
                    row_y[r] = cur;
                    cur += row_heights[r];
                    prev_act = true;
                }
            }
        }
    };
    auto span_row_bounds = [&](size_t r_start, size_t r_span, float& out_p, float& out_sz) noexcept {
        if (num_rows == 0U || r_start >= num_rows || r_span == 0U) {
            out_p = vert_wm ? cbox.content_box.x : cbox.content_box.y;
            out_sz = 0.0F;
            return;
        }
        const size_t r_end = std::min(num_rows - 1U, r_start + r_span - 1U);
        const float lo = std::min(row_y[r_start], row_y[r_end]);
        const float hi = std::max(row_y[r_start] + row_heights[r_start],
                                  row_y[r_end] + row_heights[r_end]);
        out_p = lo;
        out_sz = std::max(0.0F, hi - lo);
    };
    recompute_row_y();
    {
        auto sg_it = tree->subgrid_overrides.find(container);
        if (sg_it != tree->subgrid_overrides.end()) {
            sg_it->second.has_resolved = true;
            sg_it->second.resolved_col_widths = col_widths;
            sg_it->second.resolved_row_heights = row_heights;
        }
    }

    struct GridAlignCache {
        GravityCssAlign j_align = GRAVITY_ALIGN_STRETCH;
        GravityCssAlign a_align = GRAVITY_ALIGN_STRETCH;
        uint8_t j_flags = 0U;
        uint8_t a_flags = 0U;
        size_t share_row = 0U;
        bool is_baseline = false;
        bool is_last_baseline = false;
        bool is_orth_baseline = false;
        bool row_from_end = false;
        float baseline_from_item_top = 0.0F;
        bool has_content_base = false;
        bool content_is_last = false;
        bool content_from_end = false;
        bool content_is_orth = false;
        size_t content_share_row = 0U;
        float content_base_val = 0.0F;
        float cell_w = 0.0F;
        float cell_h = 0.0F;
        float pre_stretch_w = 0.0F;
        float pre_stretch_h = 0.0F;
    };
    std::vector<GridAlignCache> item_aligns(model.placed.size());
    std::vector<float> first_row_max_base(num_rows, 0.0F);
    std::vector<bool> first_row_has_base(num_rows, false);
    std::vector<uint32_t> first_row_base_cnt(num_rows, 0U);
    std::vector<float> last_row_max_base(num_rows, 0.0F);
    std::vector<bool> last_row_has_base(num_rows, false);
    std::vector<uint32_t> last_row_base_cnt(num_rows, 0U);
    std::vector<float> first_row_end_max_base(num_rows, 0.0F);
    std::vector<bool> first_row_end_has_base(num_rows, false);
    std::vector<uint32_t> first_row_end_base_cnt(num_rows, 0U);
    std::vector<float> last_row_end_max_base(num_rows, 0.0F);
    std::vector<bool> last_row_end_has_base(num_rows, false);
    std::vector<uint32_t> last_row_end_base_cnt(num_rows, 0U);
    struct SubgridBaselineChild {
        GravityBoxId sgi_box = GRAVITY_BOX_INVALID;
        GravityBoxId subgrid_box = GRAVITY_BOX_INVALID;
        size_t parent_row = 0U;
        size_t local_sp = 1U;
        bool is_last = false;
        bool is_vert = false;
        bool from_end = false;
        float sb_in_pr = 0.0F;
        float sb_base = 0.0F;
        float sb_b_off = 0.0F;
        float extra_start_chr = 0.0F;
        float extra_end_chr = 0.0F;
    };
    std::vector<SubgridBaselineChild> subgrid_baselines;
    std::vector<SubgridBaselineChild> subgrid_col_baselines;

    struct ColBaselineCache {
        bool is_col_base = false;
        bool is_last = false;
        bool from_end = false;
        bool is_orth = false;
        size_t share_col = 0U;
        float base_from_edge = 0.0F;
        bool has_content_base = false;
        bool content_is_last = false;
        bool content_from_end = false;
        bool content_is_orth = false;
        size_t content_share_col = 0U;
        float content_base_val = 0.0F;
    };
    std::vector<ColBaselineCache> col_aligns(model.placed.size());
    std::vector<float> col_start_max_base(num_cols, 0.0F);
    std::vector<bool> col_start_has_base(num_cols, false);
    std::vector<float> col_end_max_base(num_cols, 0.0F);
    std::vector<bool> col_end_has_base(num_cols, false);
    std::vector<float> col_last_start_max_base(num_cols, 0.0F);
    std::vector<bool> col_last_start_has_base(num_cols, false);
    std::vector<float> col_last_end_max_base(num_cols, 0.0F);
    std::vector<bool> col_last_end_has_base(num_cols, false);

    auto build_subgrid_axis_geom_pass2 = [](const std::vector<float>& p_pos,
                                            const std::vector<float>& p_sz,
                                            size_t p_start,
                                            size_t p_span,
                                            float p_gap,
                                            float sg_gap,
                                            float sg_lo_chrome,
                                            float sg_hi_chrome,
                                            bool p_rev,
                                            bool sg_rev,
                                            std::vector<float>& out_w,
                                            std::vector<float>& out_off) {
        out_w.clear();
        out_off.clear();
        if (p_span == 0U || p_start + p_span > p_sz.size() || p_start + p_span > p_pos.size()) return;
        const size_t p_end = p_start + p_span - 1U;
        const float area_lo = std::min(p_pos[p_start], p_pos[p_end]);
        const float content_lo = area_lo + sg_lo_chrome;
        const float half_diff = (sg_gap - p_gap) * kHalf;
        const bool same_order = (sg_rev == p_rev);
        out_w.reserve(p_span);
        out_off.reserve(p_span);
        for (size_t li = 0U; li < p_span; ++li) {
            const size_t p_idx = same_order ? (p_start + li) : (p_end - li);
            const float t_l = p_pos[p_idx];
            const float t_r = p_pos[p_idx] + p_sz[p_idx];
            const bool phys_left_outer = p_rev ? (p_idx == p_end) : (p_idx == p_start);
            const bool phys_right_outer = p_rev ? (p_idx == p_start) : (p_idx == p_end);
            const float adj_l = t_l + (phys_left_outer ? sg_lo_chrome : half_diff);
            const float adj_r = t_r - (phys_right_outer ? sg_hi_chrome : half_diff);
            out_w.push_back(std::max(0.0F, adj_r - adj_l));
            out_off.push_back(adj_l - content_lo);
        }
    };

    std::vector<uint8_t> col_vert_dir_mask(num_cols, 0U);
    if (!vert_wm && num_cols > 0U) {
        for (const GridPlacedItem& gi_m : model.placed) {
            if (gi_m.col >= num_cols) continue;
            const GravityComputedStyleExt* mex = box_ext(tree, gi_m.box);
            if (mex == nullptr || !is_vertical_writing_mode(mex->writing_mode)) continue;
            const uint8_t bit = is_vertical_rl_order(mex->writing_mode) ? 1U : 2U;
            col_vert_dir_mask[gi_m.col] = static_cast<uint8_t>(col_vert_dir_mask[gi_m.col] | bit);
        }
    }
    std::vector<float> item_pre_p2_h(model.placed.size(), -1.0F);
    bool has_orth_item_in_grid = false;
    for (const GridPlacedItem& gchk : model.placed) {
        const GravityComputedStyleExt* chk_ex = box_ext(tree, gchk.box);
        const bool g_vert = (chk_ex != nullptr && is_vertical_writing_mode(chk_ex->writing_mode));
        if (g_vert != vert_wm) {
            has_orth_item_in_grid = true;
            break;
        }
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
        const bool has_v_auto_m = (b.style.margin.top.unit == GRAVITY_LEN_AUTO ||
                                   b.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
        bool rows_def_ratio2 = (gi.row_span > 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
            if (!row_track_is_definite(r)) { rows_def_ratio2 = false; break; }
        }
        const bool is_ratio_inline_def =
            has_ratio_definite_opposite(b, iex, !vert_wm, vert_wm ? true : rows_def_ratio2);
        const bool normal_stretch_locked_j2 =
            b.has_intrinsic_hint && !is_stretchable_form_control(tree->document, b.dom_node, iex, &b, vert_wm);
        const bool normal_stretch_locked_a2 =
            b.has_intrinsic_hint && !is_stretchable_form_control(tree->document, b.dom_node);
        GravityCssAlign j_align =
            resolve_grid_item_align(raw_j, j_flags, normal_stretch_locked_j2 || is_ratio_inline_def,
                                    vert_wm ? has_v_auto_m : has_h_auto_m);

        const GravityCssAlign raw_a =
            b.style.has_align_self ? b.style.align_self : cbox.style.align_items;
        const uint8_t a_flags =
            b.style.has_align_self ? (iex != nullptr ? iex->align_self_flags : 0U) : default_align_flags;
        GravityCssAlign a_align =
            resolve_grid_item_align(raw_a, a_flags, normal_stretch_locked_a2, vert_wm ? has_h_auto_m : has_v_auto_m);
        if (a_align == GRAVITY_ALIGN_BASELINE && (vert_wm ? has_h_auto_m : has_v_auto_m)) {
            a_align = GRAVITY_ALIGN_FLEX_START;
        }
        bool rows_def_cyc = (gi.row_span > 0U);
        for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
            if (!row_track_is_definite(r)) { rows_def_cyc = false; break; }
        }
        bool cols_def_cyc = (gi.col_span > 0U);
        for (size_t c = gi.col; c < gi.col + gi.col_span && c < num_cols; ++c) {
            if (!col_track_is_definite(c)) { cols_def_cyc = false; break; }
        }
        const bool item_has_pct_w =
            is_pct_len(b.style.width) || is_pct_len(b.style.min_width) || is_pct_len(b.style.max_width);
        const bool item_has_pct_h =
            is_pct_len(b.style.height) || is_pct_len(b.style.min_height) || is_pct_len(b.style.max_height);
        bool row_has_orth_minmax_fr = false;
        if (!vert_wm && has_orth_item_in_grid) {
            row_has_orth_minmax_fr = true;
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                if (!model.rows[r].is_minmax || track_fr(model.rows[r]) <= 0.0F) {
                    row_has_orth_minmax_fr = false;
                    break;
                }
            }
        }
        const bool row_pct_cyc =
            !rows_def_cyc && !row_has_orth_minmax_fr && (vert_wm ? item_has_pct_w : item_has_pct_h);
        const bool col_pct_cyc = !cols_def_cyc && (vert_wm ? item_has_pct_h : item_has_pct_w);
        uint8_t eff_j_flags = j_flags;
        uint8_t eff_a_flags = a_flags;
        if (j_align == GRAVITY_ALIGN_BASELINE && col_pct_cyc) {
            j_align = ((j_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U)
                          ? GRAVITY_ALIGN_FLEX_END
                          : GRAVITY_ALIGN_FLEX_START;
            eff_j_flags = static_cast<uint8_t>(eff_j_flags & ~GRAVITY_ALIGN_FLAG_SELF_DIR);
        }
        if (a_align == GRAVITY_ALIGN_BASELINE && row_pct_cyc) {
            a_align = ((a_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U)
                          ? GRAVITY_ALIGN_FLEX_END
                          : GRAVITY_ALIGN_FLEX_START;
            eff_a_flags = static_cast<uint8_t>(eff_a_flags & ~GRAVITY_ALIGN_FLAG_SELF_DIR);
        }

        const bool item_vert_wm = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
        const bool sg_orth_2 = (item_vert_wm != vert_wm);
        const bool sg_phys_x2 =
            (iex != nullptr) && (item_vert_wm ? iex->grid_is_subgrid_rows : iex->grid_is_subgrid_cols);
        const bool sg_phys_y2 =
            (iex != nullptr) && (item_vert_wm ? iex->grid_is_subgrid_cols : iex->grid_is_subgrid_rows);
        if (vert_wm ? sg_phys_y2 : sg_phys_x2) j_align = GRAVITY_ALIGN_STRETCH;
        if (vert_wm ? sg_phys_x2 : sg_phys_y2) a_align = GRAVITY_ALIGN_STRETCH;

        const float cell_inline = span_width_cols(gi.col, gi.col_span);
        float cell_block_pos = 0.0F;
        float cell_block = 0.0F;
        if (gl_col_stack && !vert_wm && has_definite_height) {
            cell_block_pos = cbox.content_box.y;
            cell_block = content_height;
        } else {
            span_row_bounds(gi.row, gi.row_span, cell_block_pos, cell_block);
        }
        const float cell_w = vert_wm ? cell_block : cell_inline;
        const float cell_h = vert_wm ? cell_inline : cell_block;

        const bool pct_h_dep =
            is_pct_len(b.style.height) || is_pct_len(b.style.min_height) ||
            is_pct_len(b.style.max_height) || is_pct_len(b.style.width) ||
            is_pct_len(b.style.min_width) || is_pct_len(b.style.max_width);
        const bool item_auto_w = sg_phys_x2 ||
            (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
        const bool item_auto_h = sg_phys_y2 ||
            (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE);
        const GravityCssAlign x_align = vert_wm ? a_align : j_align;
        const GravityCssAlign y_align = vert_wm ? j_align : a_align;
        const bool ov_y_clips_p2 =
            (b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) ||
            (iex != nullptr && iex->overflow_y != GRAVITY_OVERFLOW_VISIBLE);
        bool rows_def2 = (gi.row_span > 0U);
        if (gl_col_stack && !vert_wm && has_definite_height) {
            rows_def2 = true;
        } else {
            for (size_t r = gi.row; r < gi.row + gi.row_span && r < num_rows; ++r) {
                const bool resolved_indef_pct =
                    (indef_resolved_total_h > 0.0F && !model.rows[r].is_minmax &&
                     is_pct_len(model.rows[r].min_len));
                if (!row_track_is_definite(r) && !resolved_indef_pct) { rows_def2 = false; break; }
            }
        }
        const bool gl_no_y_stretch2 = (gl_col_stack && !vert_wm);
        const bool stretch_container_relayout =
            (!gl_no_y_stretch2 && y_align == GRAVITY_ALIGN_STRETCH && item_auto_h && !b.has_intrinsic_hint &&
             (b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_FLEX ||
              b.kind == GRAVITY_BOX_TABLE || item_vert_wm ||
              (b.kind == GRAVITY_BOX_BLOCK &&
               ((vert_wm ? true : (rows_def2 || (has_definite_height && num_rows == 1U))) ||
                ov_y_clips_p2))));
        const bool is_sg_row_pass2 = sg_phys_y2;
        const bool want_stretch_w = (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w);
        const bool want_stretch_h = (y_align == GRAVITY_ALIGN_STRETCH && item_auto_h);
        if ((pct_h_dep || stretch_container_relayout || is_sg_row_pass2 || sg_phys_x2 || vert_wm || item_vert_wm) &&
            (is_sg_row_pass2 || sg_phys_x2 || vert_wm || item_vert_wm ||
             std::fabs(cell_h - item_pass1_avail_h[gi_idx]) > kEps) &&
            (cell_h > 0.0F || want_stretch_h) && (cell_w > 0.0F || want_stretch_w)) {
            if (row_has_orth_minmax_fr && is_pct_len(b.style.height)) {
                item_pre_p2_h[gi_idx] = b.border_box.height;
            }
            if (is_sg_row_pass2 || sg_phys_x2) {
                auto& sg_ov = tree->subgrid_overrides[gi.box];
                const GravityEdgeSizes sgp = resolve_edges_px(b.style.padding, content_width);
                const GravityEdgeSizes sgb = resolve_edges_px(b.style.border_width, content_width);
                const GravityEdgeSizes sgm = resolve_edges_px(b.style.margin, content_width);
                const float x_lo_chr = sgp.left + sgb.left + sgm.left;
                const float x_hi_chr = sgp.right + sgb.right + sgm.right;
                const float y_lo_chr = sgp.top + sgb.top + sgm.top;
                float y_hi_chr = sgp.bottom + sgb.bottom + sgm.bottom;
                float sb_h_gutter = 0.0F;
                if (opts.scrollbar_height_px > 0.0F && !item_vert_wm) {
                    const bool ov_x_auto = (b.style.overflow_x == GRAVITY_OVERFLOW_AUTO) ||
                                           (iex != nullptr && iex->overflow_x == GRAVITY_OVERFLOW_AUTO);
                    const bool ov_x_scroll = (b.style.overflow_x == GRAVITY_OVERFLOW_SCROLL) ||
                                             (iex != nullptr && iex->overflow_x == GRAVITY_OVERFLOW_SCROLL);
                    if (ov_x_scroll) {
                        sb_h_gutter = opts.scrollbar_height_px;
                    } else if (ov_x_auto) {
                        const float pad_left = b.border_box.x + sgb.left;
                        const float pad_w = std::max(0.0F, b.border_box.width - sgb.left - sgb.right);
                        float max_right = pad_left;
                        std::vector<GravityBoxId> ov_stk;
                        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            ov_stk.push_back(ch);
                        }
                        while (!ov_stk.empty()) {
                            const GravityBoxId nid = ov_stk.back();
                            ov_stk.pop_back();
                            const BoxRecord& nb = tree->boxes[nid];
                            max_right = std::max(max_right, nb.border_box.x + nb.border_box.width);
                            for (GravityBoxId ch = nb.first_child; ch != GRAVITY_BOX_INVALID;
                                 ch = tree->boxes[ch].next_sibling) {
                                ov_stk.push_back(ch);
                            }
                        }
                        constexpr float kSubgridSbEps = 0.5F;
                        if (max_right - pad_left > pad_w + kSubgridSbEps) {
                            sb_h_gutter = opts.scrollbar_height_px;
                        }
                    }
                    y_hi_chr += sb_h_gutter;
                }
                const GravityCssWritingMode sg_wm2 = (iex != nullptr) ? iex->writing_mode : c_wm;
                const bool sg_col_rev2 = is_physical_axis_reversed(sg_wm2, b.style.direction, !item_vert_wm);
                const bool sg_row_rev2 = item_vert_wm && is_vertical_rl_order(sg_wm2);
                const float sg_blk_basis =
                    ((vert_wm ? (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w)
                              : (y_align == GRAVITY_ALIGN_STRETCH && item_auto_h)))
                        ? std::max(0.0F, cell_block - (vert_wm ? (x_lo_chr + x_hi_chr) : (y_lo_chr + y_hi_chr)))
                        : (vert_wm ? b.content_box.width : b.content_box.height);
                const float p_y_gap = vert_wm ? model.col_gap
                                              : ((active_row_gaps > 0U) ? extra_row_step : model.row_gap);
                const float sg_gap_2 =
                    item_vert_wm
                        ? ((b.style.column_gap.unit != GRAVITY_LEN_NONE)
                               ? resolve_box_prop_px(tree, gi.box, "column-gap", b.style.column_gap,
                                                     sg_blk_basis, p_y_gap)
                               : p_y_gap)
                        : ((b.style.row_gap.unit != GRAVITY_LEN_NONE)
                               ? resolve_box_prop_px(tree, gi.box, "row-gap", b.style.row_gap,
                                                     sg_blk_basis, p_y_gap)
                               : p_y_gap);
                const float p_x_gap = vert_wm ? ((active_row_gaps > 0U) ? extra_row_step : model.row_gap)
                                              : model.col_gap;
                const float sg_x_gap_2 =
                    item_vert_wm
                        ? ((b.style.row_gap.unit != GRAVITY_LEN_NONE)
                               ? resolve_box_prop_px(tree, gi.box, "row-gap", b.style.row_gap,
                                                     cell_inline, p_x_gap)
                               : p_x_gap)
                        : ((b.style.column_gap.unit != GRAVITY_LEN_NONE)
                               ? resolve_box_prop_px(tree, gi.box, "column-gap", b.style.column_gap,
                                                     cell_inline, p_x_gap)
                               : p_x_gap);
                if (vert_wm) {
                    if (is_sg_row_pass2) {
                        if (sg_orth_2) {
                            sg_ov.auto_rows_from_span = false;
                            sg_ov.has_rows = true;
                            sg_ov.has_row_offsets = true;
                            sg_ov.has_row_gap = true;
                            sg_ov.row_gap = sg_gap_2;
                            build_subgrid_axis_geom_pass2(
                                col_x, col_widths, gi.col, gi.col_span, model.col_gap, sg_gap_2,
                                y_lo_chr, y_hi_chr, p_col_rev_sg, sg_row_rev2, sg_ov.row_heights,
                                sg_ov.row_offsets);
                        } else {
                            sg_ov.auto_cols_from_span = false;
                            sg_ov.has_cols = true;
                            sg_ov.has_col_offsets = true;
                            sg_ov.has_col_gap = true;
                            sg_ov.col_gap = sg_gap_2;
                            build_subgrid_axis_geom_pass2(
                                col_x, col_widths, gi.col, gi.col_span, model.col_gap, sg_gap_2,
                                y_lo_chr, y_hi_chr, p_col_rev_sg, sg_col_rev2, sg_ov.col_widths,
                                sg_ov.col_offsets);
                        }
                    }
                    if (sg_phys_x2) {
                        if (sg_orth_2) {
                            sg_ov.auto_cols_from_span = false;
                            sg_ov.has_cols = true;
                            sg_ov.has_col_offsets = true;
                            sg_ov.has_col_gap = true;
                            sg_ov.col_gap = sg_x_gap_2;
                            build_subgrid_axis_geom_pass2(
                                row_y, row_heights, gi.row, gi.row_span, p_x_gap, sg_x_gap_2,
                                x_lo_chr, x_hi_chr, p_row_rev_sg, sg_col_rev2, sg_ov.col_widths,
                                sg_ov.col_offsets);
                        } else {
                            sg_ov.auto_rows_from_span = false;
                            sg_ov.has_rows = true;
                            sg_ov.has_row_offsets = true;
                            sg_ov.has_row_gap = true;
                            sg_ov.row_gap = sg_x_gap_2;
                            build_subgrid_axis_geom_pass2(
                                row_y, row_heights, gi.row, gi.row_span, p_x_gap, sg_x_gap_2,
                                x_lo_chr, x_hi_chr, p_row_rev_sg, sg_row_rev2, sg_ov.row_heights,
                                sg_ov.row_offsets);
                        }
                    }
                } else {
                    const float eff_p_row_gap = (active_row_gaps > 0U && row_y.size() == num_rows)
                                                    ? extra_row_step
                                                    : model.row_gap;
                    if (is_sg_row_pass2) {
                        if (sg_orth_2) {
                            sg_ov.auto_cols_from_span = false;
                            sg_ov.has_cols = true;
                            sg_ov.has_col_offsets = true;
                            sg_ov.has_col_gap = true;
                            sg_ov.col_gap = sg_gap_2;
                            build_subgrid_axis_geom_pass2(
                                row_y, row_heights, gi.row, gi.row_span, eff_p_row_gap, sg_gap_2,
                                y_lo_chr, y_hi_chr, p_row_rev_sg, sg_col_rev2, sg_ov.col_widths,
                                sg_ov.col_offsets);
                        } else {
                            sg_ov.auto_rows_from_span = false;
                            sg_ov.has_rows = true;
                            sg_ov.has_row_offsets = true;
                            sg_ov.has_row_gap = true;
                            sg_ov.row_gap = sg_gap_2;
                            build_subgrid_axis_geom_pass2(
                                row_y, row_heights, gi.row, gi.row_span, eff_p_row_gap, sg_gap_2,
                                y_lo_chr, y_hi_chr, p_row_rev_sg, sg_row_rev2, sg_ov.row_heights,
                                sg_ov.row_offsets);
                        }
                    }
                    if (sg_phys_x2) {
                        if (sg_orth_2) {
                            sg_ov.auto_rows_from_span = false;
                            sg_ov.has_rows = true;
                            sg_ov.has_row_offsets = true;
                            sg_ov.has_row_gap = true;
                            sg_ov.row_gap = sg_x_gap_2;
                            build_subgrid_axis_geom_pass2(
                                col_x, col_widths, gi.col, gi.col_span, p_x_gap, sg_x_gap_2,
                                x_lo_chr, x_hi_chr, p_col_rev_sg, sg_row_rev2, sg_ov.row_heights,
                                sg_ov.row_offsets);
                        } else {
                            sg_ov.auto_cols_from_span = false;
                            sg_ov.has_cols = true;
                            sg_ov.has_col_offsets = true;
                            sg_ov.has_col_gap = true;
                            sg_ov.col_gap = sg_x_gap_2;
                            build_subgrid_axis_geom_pass2(
                                col_x, col_widths, gi.col, gi.col_span, p_x_gap, sg_x_gap_2,
                                x_lo_chr, x_hi_chr, p_col_rev_sg, sg_col_rev2, sg_ov.col_widths,
                                sg_ov.col_offsets);
                        }
                    }
                }
            }
            const bool shrink_item_w = (x_align != GRAVITY_ALIGN_STRETCH && item_auto_w);
            const GravityCssLength saved_w2 = b.style.width;
            const GravityCssLength saved_min_w2 = b.style.min_width;
            const GravityCssLength saved_max_w2 = b.style.max_width;
            const GravityCssLength saved_h2 = b.style.height;
            const GravityCssLength saved_min_h2 = b.style.min_height;
            const GravityCssLength saved_max_h2 = b.style.max_height;
            const bool suppress_cyc_min_w2 =
                !(vert_wm ? rows_def2 : cols_def_cyc) && item_auto_w &&
                iex != nullptr && iex->has_explicit_min_width &&
                b.style.min_width.unit == GRAVITY_LEN_CALC && is_pct_len(b.style.min_width);
            const bool suppress_cyc_min_h2 =
                !(vert_wm ? cols_def_cyc : rows_def2) && item_auto_h &&
                iex != nullptr && iex->has_explicit_min_height &&
                b.style.min_height.unit == GRAVITY_LEN_CALC && is_pct_len(b.style.min_height);
            if (sg_phys_x2) {
                const GravityCssLength auto_l{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                b.style.width = auto_l;
                b.style.min_width = auto_l;
                b.style.max_width = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
            } else if (suppress_cyc_min_w2) {
                b.style.min_width = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            }
            if (sg_phys_y2) {
                const GravityCssLength auto_l{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                b.style.height = auto_l;
                b.style.min_height = auto_l;
                b.style.max_height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
            } else if (suppress_cyc_min_h2) {
                b.style.min_height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            }
            bool orth_vert_wrap_h = false;
            if (!stretch_container_relayout && item_vert_wm && item_auto_h &&
                !b.has_intrinsic_hint && cell_h > 0.0F &&
                y_align != GRAVITY_ALIGN_STRETCH &&
                (!vert_wm && !rows_def2 ? true : (y_align == GRAVITY_ALIGN_BASELINE))) {
                const float est_w_cell = estimate_orthogonal_vert_item_width(tree, gi.box, cell_h, opts);
                const float est_w_unbounded =
                    estimate_orthogonal_vert_item_width(tree, gi.box, kInfinitySize * kHalf, opts);
                if (est_w_unbounded > 0.0F && est_w_cell > est_w_unbounded + kEps) {
                    orth_vert_wrap_h = true;
                }
            }
            bool ar_sized_w = false;
            if (stretch_container_relayout || orth_vert_wrap_h) {
                const float edge_basis2 = vert_wm ? cell_h : cell_w;
                const GravityEdgeSizes ipd = resolve_edges_px(b.style.padding, edge_basis2);
                const GravityEdgeSizes ibr = resolve_edges_px(b.style.border_width, edge_basis2);
                const GravityEdgeSizes img = resolve_edges_px(b.style.margin, edge_basis2);
                const float vch = ipd.top + ipd.bottom + ibr.top + ibr.bottom + img.top + img.bottom;
                const float tgt_h = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                        ? std::max(0.0F, cell_h - img.top - img.bottom)
                                        : std::max(0.0F, cell_h - vch);
                b.style.height = GravityCssLength{GRAVITY_LEN_PX, tgt_h, 0.0F};
                if (stretch_container_relayout && item_auto_w && !b.has_intrinsic_hint &&
                    iex != nullptr && iex->has_aspect_ratio && iex->aspect_ratio > 0.0F) {
                    const float ar_w_content =
                        (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                            ? std::max(0.0F, (tgt_h - ipd.top - ipd.bottom - ibr.top - ibr.bottom) *
                                                 iex->aspect_ratio)
                            : (tgt_h * iex->aspect_ratio);
                    const float ar_w =
                        (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                            ? (ar_w_content + ipd.left + ipd.right + ibr.left + ibr.right)
                            : ar_w_content;
                    b.style.width = GravityCssLength{GRAVITY_LEN_PX, ar_w, 0.0F};
                    ar_sized_w = true;
                }
            }
            const bool saved_str2 = b.is_stretched_grid_item;
            b.is_stretched_grid_item =
                (!ar_sized_w && x_align == GRAVITY_ALIGN_STRETCH && item_auto_w) ||
                (b.kind == GRAVITY_BOX_TABLE && stretch_container_relayout);
            b.content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
            FloatTracker fl_tmp;
            layout_box_node(tree, styles, gi.box, cell_w, cell_h, !shrink_item_w && !ar_sized_w,
                            opts, depth + 1U, &fl_tmp, 0.0F, nullptr);
            tree->boxes[gi.box].is_stretched_grid_item = saved_str2;
            tree->boxes[gi.box].style.width = saved_w2;
            tree->boxes[gi.box].style.min_width = saved_min_w2;
            tree->boxes[gi.box].style.max_width = saved_max_w2;
            tree->boxes[gi.box].style.height = saved_h2;
            tree->boxes[gi.box].style.min_height = saved_min_h2;
            tree->boxes[gi.box].style.max_height = saved_max_h2;
            apply_replaced_grid_stretch_width(gi.box, cell_w, x_align);
        }

        float pre_stretch_w_meas = b.border_box.width;
        float pre_stretch_h_meas = b.border_box.height;
        if (stretch_container_relayout || (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w && item_vert_wm)) {
            bool any_flow_ch = false;
            float min_ch_x = std::numeric_limits<float>::max();
            float max_ch_r = 0.0F;
            float max_ch_b = b.content_box.y;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cb = tree->boxes[ch];
                if (cb.style.position == GRAVITY_POSITION_ABSOLUTE || cb.style.position == GRAVITY_POSITION_FIXED) continue;
                if (cb.border_box.width <= 0.0F && cb.border_box.height <= 0.0F) continue;
                any_flow_ch = true;
                min_ch_x = std::min(min_ch_x, cb.border_box.x - cb.margin.left);
                max_ch_r = std::max(max_ch_r, cb.border_box.x + cb.border_box.width + cb.margin.right);
                max_ch_b = std::max(max_ch_b, cb.border_box.y + cb.border_box.height + cb.margin.bottom);
            }
            if (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w && item_vert_wm) {
                const float nat_cw = any_flow_ch ? std::max(0.0F, max_ch_r - min_ch_x) : 0.0F;
                pre_stretch_w_meas = nat_cw + b.padding.left + b.padding.right + b.border.left + b.border.right;
            }
            if (stretch_container_relayout) {
                const float nat_ch = std::max(0.0F, max_ch_b - b.content_box.y);
                pre_stretch_h_meas = nat_ch + b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
            }
        }

        if (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w && (vert_wm || sg_phys_x2)) {
            const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right +
                                   b.margin.left + b.margin.right;
            const GravityCssLength eff_min_w =
                sg_phys_x2 ? GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F} : b.style.min_width;
            const GravityCssLength eff_max_w =
                sg_phys_x2 ? GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F} : b.style.max_width;
            const float stretch_w = clamp_dimension_box(tree, gi.box, true, std::max(0.0F, cell_w - h_chrome),
                                                        eff_min_w, eff_max_w, cell_w, nullptr);
            if (sg_phys_x2 || b.has_intrinsic_hint ||
                b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE) {
                b.content_box.width = stretch_w;
            } else {
                b.content_box.width = std::max(b.content_box.width, stretch_w);
            }
            update_border_box_from_content(b);
        }
        if (!gl_no_y_stretch2 && y_align == GRAVITY_ALIGN_STRETCH && item_auto_h) {
            const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                                   b.margin.top + b.margin.bottom;
            const GravityCssLength eff_min_h =
                sg_phys_y2 ? GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F} : b.style.min_height;
            const GravityCssLength eff_max_h =
                sg_phys_y2 ? GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F} : b.style.max_height;
            const float stretch_h = clamp_dimension_box(tree, gi.box, false, std::max(0.0F, cell_h - v_chrome),
                                                        eff_min_h, eff_max_h, cell_h, nullptr);
            if (sg_phys_y2 || b.has_intrinsic_hint ||
                b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE) {
                b.content_box.height = stretch_h;
            } else {
                b.content_box.height = std::max(b.content_box.height, stretch_h);
            }
            update_border_box_from_content(b);
        }
        const float grid_item_ratio = effective_box_aspect_ratio(b, iex);
        if (!b.has_intrinsic_hint && grid_item_ratio > 0.0F && item_auto_w && item_auto_h &&
            y_align == GRAVITY_ALIGN_STRETCH && !gl_no_y_stretch2 && !vert_wm &&
            rows_def2 && b.content_box.height > 0.0F &&
            (gl_row_stack || x_align != GRAVITY_ALIGN_STRETCH)) {
            b.content_box.width = clamp_dimension_box(
                tree, gi.box, true, b.content_box.height * grid_item_ratio,
                b.style.min_width, b.style.max_width, cell_w, nullptr);
            update_border_box_from_content(b);
        }
        if (b.has_intrinsic_hint && grid_item_ratio > 0.0F) {
            if (y_align == GRAVITY_ALIGN_STRETCH && item_auto_h && item_auto_w &&
                x_align != GRAVITY_ALIGN_STRETCH) {
                b.content_box.width = clamp_dimension_box(
                    tree, gi.box, true, b.content_box.height * grid_item_ratio, b.style.min_width,
                    b.style.max_width, cell_w, nullptr);
                update_border_box_from_content(b);
            } else if (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w && item_auto_h &&
                       y_align != GRAVITY_ALIGN_STRETCH) {
                b.content_box.height = clamp_dimension_box(
                    tree, gi.box, false, b.content_box.width / grid_item_ratio, b.style.min_height,
                    b.style.max_height, cell_h, nullptr);
                update_border_box_from_content(b);
            }
        }

        GridAlignCache& ac = item_aligns[gi_idx];
        ac.j_align = j_align;
        ac.a_align = a_align;
        ac.j_flags = eff_j_flags;
        ac.a_flags = eff_a_flags;
        ac.cell_w = cell_w;
        ac.cell_h = cell_h;
        ac.pre_stretch_w = pre_stretch_w_meas;
        ac.pre_stretch_h = pre_stretch_h_meas;
        const bool is_subgrid_row_container =
            (iex != nullptr && (sg_orth_2 ? iex->grid_is_subgrid_cols : iex->grid_is_subgrid_rows));
        if (is_subgrid_row_container && num_rows > 0U) {
            ac.a_align = GRAVITY_ALIGN_FLEX_START;
            struct SubgridBaseFrame {
                GravityBoxId sg_box = GRAVITY_BOX_INVALID;
                size_t row_start = 0U;
                size_t row_span = 0U;
                float y_from_gi_row = 0.0F;
                bool is_orth = false;
                bool same_row_ord = true;
                float cum_start_chr = 0.0F;
                float cum_end_chr = 0.0F;
            };
            const GravityCssWritingMode sg_wm2 = iex->writing_mode;
            const bool sg_vert2 = is_vertical_writing_mode(sg_wm2);
            const bool sg_col_rev2 = is_physical_axis_reversed(sg_wm2, b.style.direction, !sg_vert2);
            const bool sg_row_rev2 = sg_vert2 && is_vertical_rl_order(sg_wm2);
            const bool init_same_row_ord =
                vert_wm ? (sg_orth_2 ? (sg_col_rev2 == row_rev) : (sg_row_rev2 == row_rev))
                        : (sg_orth_2 ? !sg_col_rev2 : !sg_row_rev2);
                        const float gi_row_end_pos =
                vert_wm ? (row_y[gi.row] + row_heights[gi.row]) : (row_y[gi.row] + row_heights[gi.row]);
            const float gi_border_pos =
                vert_wm ? (row_rev ? (gi_row_end_pos - b.margin.right - b.border_box.width)
                                   : (row_y[gi.row] + b.margin.left))
                        : b.margin.top;
            const float gi_start_chr =
                vert_wm ? (row_rev ? (b.padding.right + b.border.right + b.margin.right)
                                   : (b.padding.left + b.border.left + b.margin.left))
                        : (b.padding.top + b.border.top + b.margin.top);
            const float gi_end_chr =
                vert_wm ? (row_rev ? (b.padding.left + b.border.left + b.margin.left)
                                   : (b.padding.right + b.border.right + b.margin.right))
                        : (b.padding.bottom + b.border.bottom + b.margin.bottom);
            std::vector<SubgridBaseFrame> sg_stack;
            sg_stack.push_back(SubgridBaseFrame{
                gi.box, gi.row, gi.row_span, gi_border_pos, sg_orth_2, init_same_row_ord,
                gi_start_chr, gi_end_chr});
            while (!sg_stack.empty()) {
                const SubgridBaseFrame fr = sg_stack.back();
                sg_stack.pop_back();
                const BoxRecord& fbox = tree->boxes[fr.sg_box];
                const GravityComputedStyleExt* fex = box_ext(tree, fr.sg_box);
                if (fex == nullptr) continue;
                GridModel sgm_base;
                build_grid_model(tree, styles, fr.sg_box, cell_w, cell_h, opts, false, sgm_base);
                for (const GridPlacedItem& sgi : sgm_base.placed) {
                    const BoxRecord& sb = tree->boxes[sgi.box];
                    const GravityComputedStyleExt* sex = box_ext(tree, sgi.box);
                    const bool s_vert = (sex != nullptr && is_vertical_writing_mode(sex->writing_mode));
                    const bool s_orth_to_outer = (s_vert != vert_wm);
                    const bool s_is_nested_subgrid =
                        (sex != nullptr &&
                         (s_orth_to_outer ? sex->grid_is_subgrid_cols : sex->grid_is_subgrid_rows));
                    const size_t local_idx = fr.is_orth ? sgi.col : sgi.row;
                    const size_t local_sp = fr.is_orth ? sgi.col_span : sgi.row_span;
                    if (local_sp == 0U || local_idx >= fr.row_span) continue;
                    const size_t cl_sp = std::min(local_sp, fr.row_span - local_idx);
                    const size_t mapped_i =
                        fr.same_row_ord ? local_idx : (fr.row_span - local_idx - cl_sp);
                    const float sb_pos_from_gi =
                        vert_wm ? (fr.y_from_gi_row + (sb.border_box.x - fbox.border_box.x))
                                : (fr.y_from_gi_row + (sb.border_box.y - fbox.border_box.y));
                    if (s_is_nested_subgrid) {
                        const GravityCssWritingMode n_wm = sex->writing_mode;
                        const bool n_vert = is_vertical_writing_mode(n_wm);
                        const bool n_col_rev = is_physical_axis_reversed(n_wm, sb.style.direction, !n_vert);
                        const bool n_row_rev = n_vert && is_vertical_rl_order(n_wm);
                        const bool n_same_ord =
                            vert_wm ? (s_orth_to_outer ? (n_col_rev == row_rev) : (n_row_rev == row_rev))
                                    : (s_orth_to_outer ? !n_col_rev : !n_row_rev);
                        const float n_start_add =
                            vert_wm ? (row_rev ? (sb.padding.right + sb.border.right + sb.margin.right)
                                               : (sb.padding.left + sb.border.left + sb.margin.left))
                                    : (sb.padding.top + sb.border.top + sb.margin.top);
                        const float n_end_add =
                            vert_wm ? (row_rev ? (sb.padding.left + sb.border.left + sb.margin.left)
                                               : (sb.padding.right + sb.border.right + sb.margin.right))
                                    : (sb.padding.bottom + sb.border.bottom + sb.margin.bottom);
                        sg_stack.push_back(SubgridBaseFrame{
                            sgi.box, fr.row_start + mapped_i, cl_sp, sb_pos_from_gi,
                            s_orth_to_outer, n_same_ord,
                            (mapped_i == 0U ? fr.cum_start_chr : 0.0F) + n_start_add,
                            (mapped_i + cl_sp == fr.row_span ? fr.cum_end_chr : 0.0F) + n_end_add});
                        continue;
                    }
                    const GravityCssAlign s_raw_a =
                        fr.is_orth
                            ? ((sex != nullptr && sex->has_justify_self)
                                   ? sex->justify_self
                                   : fex->justify_items)
                            : (sb.style.has_align_self ? sb.style.align_self : fbox.style.align_items);
                    const uint8_t s_a_flags =
                        fr.is_orth
                            ? ((sex != nullptr && sex->has_justify_self)
                                   ? sex->justify_self_flags
                                   : fex->justify_items_flags)
                            : (sb.style.has_align_self ? (sex != nullptr ? sex->align_self_flags : 0U)
                                                       : fex->align_items_flags);
                    if (s_raw_a != GRAVITY_ALIGN_BASELINE) continue;
                    const bool s_last = ((s_a_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
                    if (!vert_wm) {
                        if (s_vert) continue;
                        const size_t pr = fr.row_start + (s_last ? (mapped_i + cl_sp - 1U) : mapped_i);
                        if (pr >= num_rows) continue;
                        const float sb_b_off = compute_box_baseline_offset(tree, sgi.box, s_last, nullptr, false, false);
                        const float row_start_rel = row_y[pr] - row_y[gi.row];
                        const float row_end_rel = row_start_rel + row_heights[pr];
                        const float sb_in_pr = sb_pos_from_gi - row_start_rel;
                        const float sb_first_base = sb_in_pr + sb_b_off;
                        const float sb_last_base = std::max(0.0F, row_end_rel - (sb_pos_from_gi + sb_b_off));
                        const float sb_val = s_last ? sb_last_base : sb_first_base;
                        auto& max_arr = s_last ? last_row_max_base : first_row_max_base;
                        auto& has_arr = s_last ? last_row_has_base : first_row_has_base;
                        auto& cnt_arr = s_last ? last_row_base_cnt : first_row_base_cnt;
                        max_arr[pr] = has_arr[pr] ? std::max(max_arr[pr], sb_val) : sb_val;
                        has_arr[pr] = true;
                        ++cnt_arr[pr];
                        subgrid_baselines.push_back(SubgridBaselineChild{
                            sgi.box, fr.sg_box, pr, cl_sp, s_last, false, false,
                            sb_in_pr, sb_first_base, sb_b_off});
                    } else {
                        const bool s_item_rtl = (sb.style.direction == GRAVITY_DIRECTION_RTL);
                        const bool s_axis_from_end =
                            s_orth_to_outer ? (s_item_rtl != row_rev)
                                            : (sex != nullptr && is_vertical_rl_order(sex->writing_mode));
                        const bool s_from_end = s_last ? !s_axis_from_end : s_axis_from_end;
                        const size_t pr = fr.row_start +
                                          ((s_from_end != row_rev) ? (mapped_i + cl_sp - 1U) : mapped_i);
                        if (pr >= num_rows) continue;
                        const float sb_b_off = compute_vertical_box_baseline_offset(
                            tree, sgi.box, s_last, s_from_end, s_orth_to_outer, false, true);
                        const float sb_abs_l = sb_pos_from_gi;
                        const float sb_abs_r = sb_abs_l + sb.border_box.width;
                        const float sb_val =
                            s_from_end ? ((row_y[pr] + row_heights[pr]) - (sb_abs_r - sb_b_off))
                                       : ((sb_abs_l + sb_b_off) - row_y[pr]);
                        auto& max_arr = s_from_end ? first_row_end_max_base : first_row_max_base;
                        auto& has_arr = s_from_end ? first_row_end_has_base : first_row_has_base;
                        auto& cnt_arr = s_from_end ? first_row_end_base_cnt : first_row_base_cnt;
                        max_arr[pr] = has_arr[pr] ? std::max(max_arr[pr], sb_val) : sb_val;
                        has_arr[pr] = true;
                        ++cnt_arr[pr];
                        const float s_extra_s = (mapped_i == 0U) ? fr.cum_start_chr : 0.0F;
                        const float s_extra_e = (mapped_i + cl_sp == fr.row_span) ? fr.cum_end_chr : 0.0F;
                        subgrid_baselines.push_back(SubgridBaselineChild{
                            sgi.box, fr.sg_box, pr, cl_sp, s_last, true, s_from_end,
                            sb_abs_l - row_y[pr], sb_val, sb_b_off, s_extra_s, s_extra_e});
                    }
                }
            }
        } else if (a_align == GRAVITY_ALIGN_BASELINE && num_rows > 0U) {
            const bool item_vert = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
            const bool cont_vert = (cex != nullptr && is_vertical_writing_mode(cex->writing_mode));
            ac.is_baseline = true;
            ac.is_last_baseline = ((a_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
            ac.is_orth_baseline = (item_vert != cont_vert);
            ac.share_row = ac.is_last_baseline ? std::min(num_rows - 1U, gi.row + gi.row_span - 1U)
                                               : std::min(num_rows - 1U, gi.row);
            const float item_blk =
                vert_wm ? (b.border_box.width + b.margin.left + b.margin.right)
                        : (b.border_box.height + b.margin.top + b.margin.bottom);
            if (vert_wm) {
                const bool item_rtl = (b.style.direction == GRAVITY_DIRECTION_RTL);
                const bool axis_from_end =
                    ac.is_orth_baseline
                        ? (item_rtl != row_rev)
                        : (iex != nullptr && is_vertical_rl_order(iex->writing_mode));
                ac.row_from_end = ac.is_last_baseline ? !axis_from_end : axis_from_end;
                /* CSS Align §9: baseline-sharing group tracks follow the physical alignment edge. */
                ac.share_row = (ac.row_from_end != row_rev)
                                   ? std::min(num_rows - 1U, gi.row + gi.row_span - 1U)
                                   : std::min(num_rows - 1U, gi.row);
                const bool use_from_end_edge_r =
                    (iex == nullptr || iex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS);
                const bool cont_edge_end =
                    use_from_end_edge_r ? ac.row_from_end : (ac.is_last_baseline ? !row_rev : row_rev);
                const float m_start = cont_edge_end ? b.margin.right : b.margin.left;
                ac.baseline_from_item_top =
                    m_start + compute_vertical_box_baseline_offset(tree, gi.box, ac.is_last_baseline,
                                                                   ac.row_from_end, ac.is_orth_baseline, false, true);
            } else {
                ac.row_from_end = false;
                const float b_top =
                    b.margin.top +
                    (ac.is_orth_baseline
                         ? b.border_box.height
                         : compute_box_baseline_offset(tree, gi.box, ac.is_last_baseline, nullptr, false, false));
                ac.baseline_from_item_top = ac.is_last_baseline ? (item_blk - b_top) : b_top;
            }
            const float row_delta = row_rev ? (row_y[ac.share_row] - row_y[gi.row])
                                            : (row_y[gi.row] - row_y[ac.share_row]);
            const float base_in_share_row =
                (!vert_wm && ac.is_last_baseline) ? ac.baseline_from_item_top : (row_delta + ac.baseline_from_item_top);
            const bool key_last = vert_wm ? false : ac.is_last_baseline;
            auto& max_arr = key_last
                                ? (ac.row_from_end ? last_row_end_max_base : last_row_max_base)
                                : (ac.row_from_end ? first_row_end_max_base : first_row_max_base);
            auto& has_arr = key_last
                                ? (ac.row_from_end ? last_row_end_has_base : last_row_has_base)
                                : (ac.row_from_end ? first_row_end_has_base : first_row_has_base);
            auto& cnt_arr = key_last
                                ? (ac.row_from_end ? last_row_end_base_cnt : last_row_base_cnt)
                                : (ac.row_from_end ? first_row_end_base_cnt : first_row_base_cnt);
            max_arr[ac.share_row] = has_arr[ac.share_row]
                                        ? std::max(max_arr[ac.share_row], base_in_share_row)
                                        : base_in_share_row;
            has_arr[ac.share_row] = true;
            ++cnt_arr[ac.share_row];
        }

        const bool is_subgrid_col_container =
            (!vert_wm && iex != nullptr &&
             (sg_orth_2 ? iex->grid_is_subgrid_rows : iex->grid_is_subgrid_cols));
        if (is_subgrid_col_container && num_cols > 0U) {
            struct SubgridColFrame {
                GravityBoxId sg_box = GRAVITY_BOX_INVALID;
                size_t col_start = 0U;
                size_t col_span = 0U;
                float x_from_outer = 0.0F;
                bool is_orth = false;
                bool same_col_ord = true;
                float cum_start_chr = 0.0F;
                float cum_end_chr = 0.0F;
            };
            const GravityCssWritingMode sg_wm_c = iex->writing_mode;
            const bool sg_vert_c = is_vertical_writing_mode(sg_wm_c);
            const bool sg_col_rev_c = is_physical_axis_reversed(sg_wm_c, b.style.direction, !sg_vert_c);
            const bool sg_row_rev_c = sg_vert_c && is_vertical_rl_order(sg_wm_c);
            const bool init_same_col_ord =
                sg_orth_2 ? (sg_row_rev_c == p_col_rev_sg) : (sg_col_rev_c == p_col_rev_sg);
            const float gi_col_end_x = col_x[gi.col] + col_widths[gi.col];
            const float gi_bx_pos = p_col_rev_sg ? (gi_col_end_x - b.margin.right - b.border_box.width)
                                                 : (col_x[gi.col] + b.margin.left);
            const float gi_c_start_chr =
                p_col_rev_sg ? (b.padding.right + b.border.right + b.margin.right)
                             : (b.padding.left + b.border.left + b.margin.left);
            const float gi_c_end_chr =
                p_col_rev_sg ? (b.padding.left + b.border.left + b.margin.left)
                             : (b.padding.right + b.border.right + b.margin.right);
            std::vector<SubgridColFrame> c_stack;
            c_stack.push_back(SubgridColFrame{
                gi.box, gi.col, gi.col_span, gi_bx_pos, sg_orth_2, init_same_col_ord,
                gi_c_start_chr, gi_c_end_chr});
            while (!c_stack.empty()) {
                const SubgridColFrame fr = c_stack.back();
                c_stack.pop_back();
                const BoxRecord& fbox = tree->boxes[fr.sg_box];
                const GravityComputedStyleExt* fex = box_ext(tree, fr.sg_box);
                if (fex == nullptr) continue;
                GridModel sgm_cb;
                build_grid_model(tree, styles, fr.sg_box, cell_w, cell_h, opts, false, sgm_cb);
                for (const GridPlacedItem& sgi : sgm_cb.placed) {
                    const BoxRecord& sb = tree->boxes[sgi.box];
                    const GravityComputedStyleExt* sex = box_ext(tree, sgi.box);
                    const bool s_vert = (sex != nullptr && is_vertical_writing_mode(sex->writing_mode));
                    const bool s_is_nested_subgrid =
                        (sex != nullptr && (s_vert ? sex->grid_is_subgrid_rows : sex->grid_is_subgrid_cols));
                    const size_t local_idx = fr.is_orth ? sgi.row : sgi.col;
                    const size_t local_sp = fr.is_orth ? sgi.row_span : sgi.col_span;
                    if (local_sp == 0U || local_idx >= fr.col_span) continue;
                    const size_t cl_sp = std::min(local_sp, fr.col_span - local_idx);
                    const size_t mapped_i =
                        fr.same_col_ord ? local_idx : (fr.col_span - local_idx - cl_sp);
                    const float sb_abs_l = fr.x_from_outer + (sb.border_box.x - fbox.border_box.x);
                    if (s_is_nested_subgrid) {
                        const GravityCssWritingMode n_wm = sex->writing_mode;
                        const bool n_vert = is_vertical_writing_mode(n_wm);
                        const bool n_col_rev = is_physical_axis_reversed(n_wm, sb.style.direction, !n_vert);
                        const bool n_row_rev = n_vert && is_vertical_rl_order(n_wm);
                        const bool n_same_ord =
                            n_vert ? (n_row_rev == p_col_rev_sg) : (n_col_rev == p_col_rev_sg);
                        const float n_s_add =
                            p_col_rev_sg ? (sb.padding.right + sb.border.right + sb.margin.right)
                                         : (sb.padding.left + sb.border.left + sb.margin.left);
                        const float n_e_add =
                            p_col_rev_sg ? (sb.padding.left + sb.border.left + sb.margin.left)
                                         : (sb.padding.right + sb.border.right + sb.margin.right);
                        c_stack.push_back(SubgridColFrame{
                            sgi.box, fr.col_start + mapped_i, cl_sp, sb_abs_l, n_vert, n_same_ord,
                            (mapped_i == 0U ? fr.cum_start_chr : 0.0F) + n_s_add,
                            (mapped_i + cl_sp == fr.col_span ? fr.cum_end_chr : 0.0F) + n_e_add});
                        continue;
                    }
                    const GravityCssAlign s_raw_j =
                        fr.is_orth
                            ? (sb.style.has_align_self ? sb.style.align_self : fbox.style.align_items)
                            : ((sex != nullptr && sex->has_justify_self) ? sex->justify_self : fex->justify_items);
                    const uint8_t s_j_flags =
                        fr.is_orth
                            ? (sb.style.has_align_self ? (sex != nullptr ? sex->align_self_flags : 0U)
                                                       : fex->align_items_flags)
                            : ((sex != nullptr && sex->has_justify_self) ? sex->justify_self_flags
                                                                         : fex->justify_items_flags);
                    if (s_raw_j != GRAVITY_ALIGN_BASELINE || !s_vert) continue;
                    const bool s_last = ((s_j_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
                    const bool s_axis_from_end = is_vertical_rl_order(sex->writing_mode);
                    const bool s_from_end = s_last ? !s_axis_from_end : s_axis_from_end;
                    const size_t pc = fr.col_start +
                                      ((s_from_end != p_col_rev_sg) ? (mapped_i + cl_sp - 1U) : mapped_i);
                    if (pc >= num_cols) continue;
                    const float sb_b_off = compute_vertical_box_baseline_offset(
                        tree, sgi.box, s_last, s_from_end, false, false, false);
                    const float sb_abs_r = sb_abs_l + sb.border_box.width;
                    const float sb_val =
                        s_from_end ? ((col_x[pc] + col_widths[pc]) - (sb_abs_r - sb_b_off))
                                   : ((sb_abs_l + sb_b_off) - col_x[pc]);
                    auto& mx_arr = s_from_end ? col_end_max_base : col_start_max_base;
                    auto& hs_arr = s_from_end ? col_end_has_base : col_start_has_base;
                    mx_arr[pc] = hs_arr[pc] ? std::max(mx_arr[pc], sb_val) : sb_val;
                    hs_arr[pc] = true;
                    subgrid_col_baselines.push_back(SubgridBaselineChild{
                        sgi.box, fr.sg_box, pc, cl_sp, s_last, true, s_from_end,
                        sb_abs_l - col_x[pc], sb_val, sb_b_off,
                        (mapped_i == 0U ? fr.cum_start_chr : 0.0F),
                        (mapped_i + cl_sp == fr.col_span ? fr.cum_end_chr : 0.0F)});
                }
            }
        }
        if (j_align == GRAVITY_ALIGN_BASELINE && num_cols > 0U) {
            const bool item_vert = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
            const bool cont_vert = (cex != nullptr && is_vertical_writing_mode(cex->writing_mode));
            const bool parallel_to_col_axis = (item_vert != cont_vert);
            ColBaselineCache& cc = col_aligns[gi_idx];
            cc.is_col_base = true;
            cc.is_last = ((j_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
            cc.is_orth = !parallel_to_col_axis;
            cc.share_col = cc.is_last ? std::min(num_cols - 1U, gi.col + gi.col_span - 1U)
                                      : std::min(num_cols - 1U, gi.col);
            const float item_il =
                vert_wm ? (b.border_box.height + b.margin.top + b.margin.bottom)
                        : (b.border_box.width + b.margin.left + b.margin.right);
            if (!vert_wm) {
                const bool axis_from_end =
                    parallel_to_col_axis
                        ? (iex != nullptr && is_vertical_rl_order(iex->writing_mode))
                        : p_col_rev_sg;
                cc.from_end = cc.is_last ? !axis_from_end : axis_from_end;
                /* CSS Align §9: baseline-sharing group tracks follow the physical alignment edge. */
                cc.share_col = (cc.from_end != p_col_rev_sg)
                                   ? std::min(num_cols - 1U, gi.col + gi.col_span - 1U)
                                   : std::min(num_cols - 1U, gi.col);
                const bool use_from_end_edge =
                    (iex == nullptr || iex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS);
                const bool cont_edge_end =
                    use_from_end_edge ? cc.from_end : (cc.is_last ? !p_col_rev_sg : p_col_rev_sg);
                const float m_edge = cont_edge_end ? b.margin.right : b.margin.left;
                const bool col_mixed_vert_dirs =
                    (cc.share_col < col_vert_dir_mask.size() && col_vert_dir_mask[cc.share_col] == 3U);
                cc.base_from_edge =
                    m_edge + compute_vertical_box_baseline_offset(tree, gi.box, cc.is_last,
                                                                  cc.from_end, cc.is_orth, false,
                                                                  col_mixed_vert_dirs);
            } else {
                cc.from_end = false;
                const bool cont_central_j =
                    (cex != nullptr &&
                     cex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                     cex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                     cex->writing_mode != GRAVITY_WM_SIDEWAYS_RL);
                const float b_top =
                    b.margin.top +
                    (cc.is_orth
                         ? (cont_central_j ? (b.border_box.height * kHalf) : b.border_box.height)
                         : compute_box_baseline_offset(tree, gi.box, cc.is_last, nullptr));
                cc.base_from_edge = cc.is_last ? (item_il - b_top) : b_top;
            }
            const float c_delta =
                vert_wm ? 0.0F
                        : (cc.from_end
                               ? (p_col_rev_sg ? (col_x[gi.col] - col_x[cc.share_col]) : 0.0F)
                               : (p_col_rev_sg ? (col_x[cc.share_col] - col_x[gi.col])
                                               : (col_x[gi.col] - col_x[cc.share_col])));
            const float base_in_col = (vert_wm && cc.is_last) ? cc.base_from_edge : (c_delta + cc.base_from_edge);
            const bool key_last_c = !vert_wm ? false : cc.is_last;
            auto& mx_arr = key_last_c ? (cc.from_end ? col_last_end_max_base : col_last_start_max_base)
                                      : (cc.from_end ? col_end_max_base : col_start_max_base);
            auto& hs_arr = key_last_c ? (cc.from_end ? col_last_end_has_base : col_last_start_has_base)
                                      : (cc.from_end ? col_end_has_base : col_start_has_base);
            mx_arr[cc.share_col] = hs_arr[cc.share_col] ? std::max(mx_arr[cc.share_col], base_in_col) : base_in_col;
            hs_arr[cc.share_col] = true;
        }

        {
            const uint8_t ac_cflags = (iex != nullptr) ? iex->align_content_flags : 0U;
            const bool item_vert_c = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
            const bool cont_vert_c = (cex != nullptr && is_vertical_writing_mode(cex->writing_mode));
            const bool cb_on_row = (item_vert_c == cont_vert_c);
            const bool cb_cyc = cb_on_row ? row_pct_cyc : col_pct_cyc;
            if (b.style.align_content == GRAVITY_ALIGN_BASELINE &&
                b.kind != GRAVITY_BOX_GRID && b.kind != GRAVITY_BOX_FLEX && !cb_cyc) {
                const bool cb_last = ((ac_cflags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
                if (cb_on_row && num_rows > 0U) {
                    ac.has_content_base = true;
                    ac.content_is_last = cb_last;
                    ac.content_is_orth = false;
                    ac.content_share_row = cb_last ? std::min(num_rows - 1U, gi.row + gi.row_span - 1U)
                                                   : std::min(num_rows - 1U, gi.row);
                    const float item_blk =
                        vert_wm ? (b.border_box.width + b.margin.left + b.margin.right)
                                : (b.border_box.height + b.margin.top + b.margin.bottom);
                    if (vert_wm) {
                        const bool axis_fe = (iex != nullptr && is_vertical_rl_order(iex->writing_mode));
                        ac.content_from_end = cb_last ? !axis_fe : axis_fe;
                        const bool cont_edge_end = cb_last ? !row_rev : row_rev;
                        const float m_edge = cont_edge_end ? b.margin.right : b.margin.left;
                        ac.content_base_val =
                            m_edge + compute_vertical_box_baseline_offset(tree, gi.box, cb_last,
                                                                          ac.content_from_end, false, false, false);
                    } else {
                        ac.content_from_end = false;
                        const float b_top =
                            b.margin.top + compute_box_baseline_offset(tree, gi.box, cb_last, nullptr);
                        ac.content_base_val = cb_last ? (item_blk - b_top) : b_top;
                    }
                    const float r_delta = row_rev ? (row_y[ac.content_share_row] - row_y[gi.row])
                                                  : (row_y[gi.row] - row_y[ac.content_share_row]);
                    const float b_row =
                        (!vert_wm && cb_last) ? ac.content_base_val : (r_delta + ac.content_base_val);
                    const bool key_last_rc = vert_wm ? false : cb_last;
                    auto& mx_arr = key_last_rc
                                       ? (ac.content_from_end ? last_row_end_max_base : last_row_max_base)
                                       : (ac.content_from_end ? first_row_end_max_base : first_row_max_base);
                    auto& hs_arr = key_last_rc
                                       ? (ac.content_from_end ? last_row_end_has_base : last_row_has_base)
                                       : (ac.content_from_end ? first_row_end_has_base : first_row_has_base);
                    auto& cn_arr = key_last_rc
                                       ? (ac.content_from_end ? last_row_end_base_cnt : last_row_base_cnt)
                                       : (ac.content_from_end ? first_row_end_base_cnt : first_row_base_cnt);
                    mx_arr[ac.content_share_row] =
                        hs_arr[ac.content_share_row] ? std::max(mx_arr[ac.content_share_row], b_row) : b_row;
                    hs_arr[ac.content_share_row] = true;
                    ++cn_arr[ac.content_share_row];
                } else if (!cb_on_row && num_cols > 0U) {
                    ColBaselineCache& cc = col_aligns[gi_idx];
                    cc.has_content_base = true;
                    cc.content_is_last = cb_last;
                    cc.content_is_orth = false;
                    cc.content_share_col = cb_last ? std::min(num_cols - 1U, gi.col + gi.col_span - 1U)
                                                   : std::min(num_cols - 1U, gi.col);
                    const float item_il =
                        vert_wm ? (b.border_box.height + b.margin.top + b.margin.bottom)
                                : (b.border_box.width + b.margin.left + b.margin.right);
                    if (!vert_wm) {
                        const bool axis_fe = (iex != nullptr && is_vertical_rl_order(iex->writing_mode));
                        cc.content_from_end = cb_last ? !axis_fe : axis_fe;
                        const bool use_from_end_edge =
                            (iex == nullptr || iex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS);
                        const bool cont_edge_end =
                            use_from_end_edge ? cc.content_from_end
                                              : (cb_last ? !p_col_rev_sg : p_col_rev_sg);
                        const float m_edge = cont_edge_end ? b.margin.right : b.margin.left;
                        cc.content_base_val =
                            m_edge + compute_vertical_box_baseline_offset(tree, gi.box, cb_last,
                                                                          cc.content_from_end, false, false, false);
                    } else {
                        cc.content_from_end = false;
                        const float b_top =
                            b.margin.top + compute_box_baseline_offset(tree, gi.box, cb_last, nullptr);
                        cc.content_base_val = cb_last ? (item_il - b_top) : b_top;
                    }
                    const float c_dlt =
                        vert_wm ? 0.0F
                                : (p_col_rev_sg ? (col_x[cc.content_share_col] - col_x[gi.col])
                                                : (col_x[gi.col] - col_x[cc.content_share_col]));
                    const float b_col =
                        (vert_wm && cb_last) ? cc.content_base_val : (c_dlt + cc.content_base_val);
                    const bool key_last_cc = !vert_wm ? false : cb_last;
                    auto& mx_arr =
                        key_last_cc ? (cc.content_from_end ? col_last_end_max_base : col_last_start_max_base)
                                    : (cc.content_from_end ? col_end_max_base : col_start_max_base);
                    auto& hs_arr =
                        key_last_cc ? (cc.content_from_end ? col_last_end_has_base : col_last_start_has_base)
                                    : (cc.content_from_end ? col_end_has_base : col_start_has_base);
                    mx_arr[cc.content_share_col] =
                        hs_arr[cc.content_share_col] ? std::max(mx_arr[cc.content_share_col], b_col) : b_col;
                    hs_arr[cc.content_share_col] = true;
                }
            }
        }
    }

    auto apply_content_baseline_pad = [&](BoxRecord& b,
                                          const GravityComputedStyleExt* iex,
                                          bool is_last,
                                          GravityCssAlign align_self,
                                          float d_c,
                                          float pre_w,
                                          float pre_h) noexcept {
        const bool item_vert_c = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
        if (!item_vert_c) {
            const bool is_str_h =
                (align_self == GRAVITY_ALIGN_STRETCH) &&
                (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE);
            if (!is_last) {
                b.padding.top += d_c;
                b.content_box.y += d_c;
                for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    shift_box_subtree(tree, ch, 0.0F, d_c);
                }
            } else {
                b.padding.bottom += d_c;
            }
            const float new_bh = is_str_h ? std::max(b.border_box.height, pre_h + d_c)
                                          : (b.border_box.height + d_c);
            b.border_box.height = new_bh;
            b.content_box.height =
                std::max(0.0F, new_bh - b.padding.top - b.padding.bottom - b.border.top - b.border.bottom);
            return;
        }
        const bool is_rl_c = is_vertical_rl_order(iex->writing_mode);
        const bool add_right = is_last ? !is_rl_c : is_rl_c;
        const bool is_str_w =
            (align_self == GRAVITY_ALIGN_STRETCH) &&
            (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
        const float old_bw = b.border_box.width;
        const float new_bw = is_str_w ? std::max(old_bw, pre_w + d_c) : (old_bw + d_c);
        if (add_right) {
            b.padding.right += d_c;
        } else {
            b.padding.left += d_c;
            b.content_box.x += d_c;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                shift_box_subtree(tree, ch, d_c, 0.0F);
            }
        }
        b.border_box.width = new_bw;
        b.content_box.width =
            std::max(0.0F, new_bw - b.padding.left - b.padding.right - b.border.left - b.border.right);
        if (add_right && is_rl_c) {
            const float ch_dx = (new_bw - old_bw) - d_c;
            if (std::fabs(ch_dx) > kEps) {
                for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    shift_box_subtree(tree, ch, ch_dx, 0.0F);
                }
            }
        }
    };

    auto clamp_baseline_track_req = [&](const BoxRecord& b,
                                        const GravityComputedStyleExt* iex,
                                        const GridTrackSpec& tr,
                                        bool axis_is_h,
                                        bool axis_def,
                                        float axis_avail,
                                        float item_outer,
                                        float d_base) noexcept -> float {
        /* CSS Grid §6.6: When a track has an `auto` min and a fixed max sizing function,
         * clamp the item's automatic minimum contribution (excluding its baseline shim)
         * to the remaining stretch fit (fixed_max - d_base), floored by outer chrome. */
        const GravityCssLength bmn = effective_min_len(tr);
        const GravityCssLength bmx = effective_max_len(tr);
        if (bmn.unit != GRAVITY_LEN_AUTO || !is_fixed_len(bmx, axis_def)) {
            return d_base + item_outer;
        }
        const GravityCssLength pref = axis_is_h ? b.style.width : b.style.height;
        const bool item_auto_b = (pref.unit == GRAVITY_LEN_AUTO ||
                                  pref.unit == GRAVITY_LEN_NONE ||
                                  pref.unit == GRAVITY_LEN_STRETCH);
        const GravityCssLength mn_l = axis_is_h ? b.style.min_width : b.style.min_height;
        const bool has_mn =
            (iex != nullptr) && (axis_is_h ? iex->has_explicit_min_width : iex->has_explicit_min_height);
        const bool item_auto_min_b = (mn_l.unit == GRAVITY_LEN_AUTO ||
                                      mn_l.unit == GRAVITY_LEN_NONE ||
                                      !has_mn);
        if (!item_auto_b || !item_auto_min_b) {
            return d_base + item_outer;
        }
        const float fixed_max = std::max(0.0F, resolve_length_px(bmx, axis_avail, 0.0F));
        const float item_pbm =
            axis_is_h ? (b.padding.left + b.padding.right +
                         b.border.left + b.border.right +
                         b.margin.left + b.margin.right)
                      : (b.padding.top + b.padding.bottom +
                         b.border.top + b.border.bottom +
                         b.margin.top + b.margin.bottom);
        const float clamped_blk = std::max(item_pbm, std::min(item_outer, fixed_max - d_base));
        return d_base + clamped_blk;
    };

    bool row_base_grew = false;
    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        BoxRecord& b = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GridAlignCache& ac = item_aligns[gi_idx];
        const ColBaselineCache& cc = col_aligns[gi_idx];
        if (ac.has_content_base) {
            const float r_delta = row_rev ? (row_y[ac.content_share_row] - row_y[gi.row])
                                          : (row_y[gi.row] - row_y[ac.content_share_row]);
            const float base_in_r =
                (!vert_wm && ac.content_is_last) ? ac.content_base_val : (r_delta + ac.content_base_val);
            const bool key_last_rc = vert_wm ? false : ac.content_is_last;
            const float group_max =
                key_last_rc
                    ? (ac.content_from_end ? last_row_end_max_base[ac.content_share_row]
                                           : last_row_max_base[ac.content_share_row])
                    : (ac.content_from_end ? first_row_end_max_base[ac.content_share_row]
                                           : first_row_max_base[ac.content_share_row]);
            const float d_c = std::max(0.0F, group_max - base_in_r);
            if (d_c > kEps) {
                apply_content_baseline_pad(b, iex, ac.content_is_last, ac.a_align, d_c, ac.pre_stretch_w,
                                           ac.pre_stretch_h);
                if (gi.row_span == 1U && !row_track_is_definite(ac.content_share_row)) {
                    const bool item_vert_c = (iex != nullptr && is_vertical_writing_mode(iex->writing_mode));
                    const float need_r = item_vert_c ? (b.border_box.width + b.margin.left + b.margin.right)
                                                     : (b.border_box.height + b.margin.top + b.margin.bottom);
                    if (need_r > row_heights[ac.content_share_row]) {
                        row_heights[ac.content_share_row] = need_r;
                        row_base_grew = true;
                    }
                }
            }
        }
        if (cc.has_content_base) {
            const float c_dlt =
                vert_wm ? 0.0F
                        : (p_col_rev_sg ? (col_x[cc.content_share_col] - col_x[gi.col])
                                        : (col_x[gi.col] - col_x[cc.content_share_col]));
            const float base_in_c =
                (vert_wm && cc.content_is_last) ? cc.content_base_val : (c_dlt + cc.content_base_val);
            const bool key_last_cc = !vert_wm ? false : cc.content_is_last;
            const auto& mx_arr =
                key_last_cc ? (cc.content_from_end ? col_last_end_max_base : col_last_start_max_base)
                            : (cc.content_from_end ? col_end_max_base : col_start_max_base);
            const float d_c = std::max(0.0F, mx_arr[cc.content_share_col] - base_in_c);
            if (d_c > kEps) {
                apply_content_baseline_pad(b, iex, cc.content_is_last, ac.j_align, d_c, ac.pre_stretch_w,
                                           ac.pre_stretch_h);
            }
        }
        if (!ac.is_baseline) continue;
        const float row_delta =
            ac.row_from_end ? (row_rev ? (row_y[gi.row] - row_y[ac.share_row]) : 0.0F)
                            : (row_rev ? (row_y[ac.share_row] - row_y[gi.row])
                                       : (row_y[gi.row] - row_y[ac.share_row]));
        const float base_in_share_row =
            (!vert_wm && ac.is_last_baseline) ? ac.baseline_from_item_top : (row_delta + ac.baseline_from_item_top);
        const bool key_last = vert_wm ? false : ac.is_last_baseline;
        const float group_max =
            key_last
                ? (ac.row_from_end ? last_row_end_max_base[ac.share_row]
                                   : last_row_max_base[ac.share_row])
                : (ac.row_from_end ? first_row_end_max_base[ac.share_row]
                                   : first_row_max_base[ac.share_row]);
        const float d_base = std::max(0.0F, group_max - base_in_share_row);
        if (gi.row_span == 1U && !row_track_is_definite(ac.share_row)) {
            const float eff_bh = (!vert_wm && is_pct_len(b.style.height) && item_pre_p2_h[gi_idx] >= 0.0F)
                                     ? item_pre_p2_h[gi_idx]
                                     : b.border_box.height;
            const float item_blk = vert_wm
                                       ? (b.border_box.width + b.margin.left + b.margin.right)
                                       : (eff_bh + b.margin.top + b.margin.bottom);
            float req_h = clamp_baseline_track_req(
                b, iex, model.rows[ac.share_row], vert_wm, has_def_rows, block_avail, item_blk, d_base);
            const bool has_explicit_def_row_cap =
                has_def_rows &&
                (vert_wm ? (cbox.style.width.unit == GRAVITY_LEN_PX ||
                            cbox.style.width.unit == GRAVITY_LEN_PERCENT ||
                            cbox.style.width.unit == GRAVITY_LEN_CALC)
                         : (cbox.style.height.unit == GRAVITY_LEN_PX ||
                            cbox.style.height.unit == GRAVITY_LEN_PERCENT ||
                            cbox.style.height.unit == GRAVITY_LEN_CALC));
            if (has_explicit_def_row_cap && ac.is_orth_baseline) {
                float other_rows_sum = model.row_gap * static_cast<float>(active_row_gaps);
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (!row_collapsed[r] && r != ac.share_row) other_rows_sum += row_heights[r];
                }
                req_h = std::min(req_h, std::max(row_heights[ac.share_row], block_avail - other_rows_sum));
            }
            if (req_h > row_heights[ac.share_row]) {
                float extra_need = req_h - row_heights[ac.share_row];
                row_heights[ac.share_row] = req_h;
                row_base_grew = true;
                for (const GridIntrinsicSpanItem& sp : row_span_items) {
                    if (extra_need <= kEps) break;
                    if (ac.share_row < sp.start || ac.share_row >= sp.start + sp.span) continue;
                    for (size_t r = sp.start; r < sp.start + sp.span && r < num_rows && extra_need > kEps; ++r) {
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
    if (gl_row_stack && !vert_wm) {
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r] || row_track_is_definite(r) || !first_row_has_base[r]) continue;
            const float shared_bl = first_row_max_base[r];
            for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
                const GridPlacedItem& gi = model.placed[gi_idx];
                const GridAlignCache& ac = item_aligns[gi_idx];
                if (gi.has_explicit_row || gi.row_span != 1U ||
                    !ac.is_baseline || ac.is_last_baseline) {
                    continue;
                }
                const BoxRecord& b = tree->boxes[gi.box];
                const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
                const float eff_bh = (ac.pre_stretch_h > 0.0F && ac.a_align == GRAVITY_ALIGN_STRETCH)
                                         ? ac.pre_stretch_h
                                         : b.border_box.height;
                const float item_blk = eff_bh + b.margin.top + b.margin.bottom;
                const float d_base = std::max(0.0F, shared_bl - ac.baseline_from_item_top);
                const float req_v = clamp_baseline_track_req(
                    b, iex, model.rows[r], false, has_def_rows, block_avail, item_blk, d_base);
                if (req_v > row_heights[r]) {
                    row_heights[r] = req_v;
                    row_base_grew = true;
                }
            }
        }
    }
    for (const SubgridBaselineChild& sbc : subgrid_baselines) {
        if (sbc.parent_row >= num_rows) continue;
        if (sbc.is_vert) {
            const float gmax = sbc.from_end ? first_row_end_max_base[sbc.parent_row]
                                            : first_row_max_base[sbc.parent_row];
            const float d_shift = std::max(0.0F, gmax - sbc.sb_base);
            if (d_shift > kEps) {
                shift_box_subtree(tree, sbc.sgi_box, sbc.from_end ? -d_shift : d_shift, 0.0F);
            }
            if (sbc.local_sp == 1U && !row_track_is_definite(sbc.parent_row)) {
                const BoxRecord& sb = tree->boxes[sbc.sgi_box];
                const float req_base =
                    sbc.from_end
                        ? (gmax + (sb.border_box.width - sbc.sb_b_off) + sb.margin.left +
                           sbc.extra_end_chr)
                        : (gmax + (sb.border_box.width - sbc.sb_b_off) + sb.margin.right +
                           sbc.extra_start_chr);
                if (row_was_stretched[sbc.parent_row] &&
                    req_base > row_pre_stretch_h[sbc.parent_row] + kEps) {
                    row_pre_stretch_h[sbc.parent_row] = req_base;
                    row_base_grew = true;
                } else if (!row_was_stretched[sbc.parent_row] && d_shift > kEps &&
                           req_base > row_heights[sbc.parent_row] + kEps) {
                    row_heights[sbc.parent_row] = req_base;
                    row_base_grew = true;
                }
            }
            continue;
        }
        const float dy_shift =
            sbc.is_last
                ? ((row_heights[sbc.parent_row] - last_row_max_base[sbc.parent_row]) - sbc.sb_base)
                : std::max(0.0F, first_row_max_base[sbc.parent_row] - sbc.sb_base);
        if (std::fabs(dy_shift) > kEps) {
            shift_box_subtree(tree, sbc.sgi_box, 0.0F, dy_shift);
        }
        if (sbc.local_sp == 1U && !row_track_is_definite(sbc.parent_row) && !sbc.is_last &&
            dy_shift > kEps) {
            const BoxRecord& sb = tree->boxes[sbc.sgi_box];
            const BoxRecord& psub = tree->boxes[sbc.subgrid_box];
            const float need_h =
                sbc.sb_in_pr + dy_shift + sb.border_box.height + sb.margin.bottom;
            const float req_row_h =
                need_h + (psub.padding.bottom + psub.border.bottom + psub.margin.bottom);
            if (req_row_h > row_heights[sbc.parent_row] + kEps) {
                row_heights[sbc.parent_row] = req_row_h;
                row_base_grew = true;
            }
        }
    }
    const bool is_shrink_wrap_grid =
        (cbox.style.width.unit == GRAVITY_LEN_AUTO || cbox.style.width.unit == GRAVITY_LEN_NONE) &&
        !cbox.is_stretched_grid_item &&
        (cbox.style.float_mode != GRAVITY_FLOAT_NONE || is_inline_display(cbox.style.display) ||
         cbox.style.position == GRAVITY_POSITION_ABSOLUTE || cbox.style.position == GRAVITY_POSITION_FIXED ||
         (cbox.parent != GRAVITY_BOX_INVALID && cbox.parent < tree->boxes.size() &&
          (tree->boxes[cbox.parent].kind == GRAVITY_BOX_FLEX ||
           tree->boxes[cbox.parent].kind == GRAVITY_BOX_GRID)));
    if (vert_wm && (is_shrink_wrap_grid || !has_def_rows)) {
        size_t act_r = 0U;
        float used_rw = 0.0F;
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            used_rw += row_heights[r];
            ++act_r;
        }
        if (act_r > 1U) used_rw += model.row_gap * static_cast<float>(act_r - 1U);
        if (cbox.style.max_width.unit == GRAVITY_LEN_PX) {
            const GravityEdgeSizes c_pad = resolve_edges_px(cbox.style.padding, content_width);
            const GravityEdgeSizes c_brd = resolve_edges_px(cbox.style.border_width, content_width);
            const float hchr = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                   ? (c_pad.left + c_pad.right + c_brd.left + c_brd.right)
                                   : 0.0F;
            used_rw = std::min(used_rw, std::max(0.0F, cbox.style.max_width.value - hchr));
        }
        if (!has_def_rows || used_rw > content_width + kEps) {
            content_width = used_rw;
            block_avail = used_rw;
            tree->boxes[container].content_box.width = used_rw;
        }
    }
    const std::vector<float> old_row_y_sg = row_y;
    const std::vector<float> old_row_h_sg = row_heights;
    if (vert_wm && row_base_grew && row_stretch_add_each > kEps && has_def_rows &&
        align_normal_or_stretch) {
        size_t stretch_row_cnt = 0U;
        float base_sum = model.row_gap * static_cast<float>(active_row_gaps);
        for (size_t r = 0U; r < num_rows; ++r) {
            if (row_collapsed[r]) continue;
            if (row_was_stretched[r]) {
                ++stretch_row_cnt;
                base_sum += row_pre_stretch_h[r];
            } else {
                base_sum += row_heights[r];
            }
        }
        if (stretch_row_cnt > 0U) {
            const float new_add =
                std::max(0.0F, target_row_total_h - base_sum) / static_cast<float>(stretch_row_cnt);
            for (size_t r = 0U; r < num_rows; ++r) {
                if (row_collapsed[r] || !row_was_stretched[r]) continue;
                row_heights[r] = row_pre_stretch_h[r] + new_add;
            }
        }
    }
    recompute_row_y();
    if (!subgrid_baselines.empty()) {
        for (const SubgridBaselineChild& sbc : subgrid_baselines) {
            if (sbc.parent_row >= num_rows || sbc.parent_row >= old_row_y_sg.size()) continue;
            if (sbc.is_vert) {
                const float d_shift_r =
                    sbc.from_end
                        ? ((row_y[sbc.parent_row] + row_heights[sbc.parent_row]) -
                           (old_row_y_sg[sbc.parent_row] + old_row_h_sg[sbc.parent_row]))
                        : (row_y[sbc.parent_row] - old_row_y_sg[sbc.parent_row]);
                if (std::fabs(d_shift_r) > kEps) {
                    shift_box_subtree(tree, sbc.sgi_box, d_shift_r, 0.0F);
                }
            } else {
                const float d_row = row_y[sbc.parent_row] - old_row_y_sg[sbc.parent_row];
                if (std::fabs(d_row) > kEps) {
                    shift_box_subtree(tree, sbc.sgi_box, 0.0F, d_row);
                }
            }
        }
    }
    {
        auto sg_it = tree->subgrid_overrides.find(container);
        if (sg_it != tree->subgrid_overrides.end()) {
            sg_it->second.has_resolved = true;
            sg_it->second.resolved_col_widths = col_widths;
            sg_it->second.resolved_row_heights = row_heights;
        }
    }

    bool col_base_grew = false;
    for (const SubgridBaselineChild& sbc : subgrid_col_baselines) {
        if (sbc.parent_row >= num_cols) continue;
        const float gmax = sbc.from_end ? col_end_max_base[sbc.parent_row]
                                        : col_start_max_base[sbc.parent_row];
        const float d_shift = std::max(0.0F, gmax - sbc.sb_base);
        if (d_shift > kEps) {
            shift_box_subtree(tree, sbc.sgi_box, sbc.from_end ? -d_shift : d_shift, 0.0F);
        }
    }
    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        const BoxRecord& b = tree->boxes[gi.box];
        const ColBaselineCache& cc = col_aligns[gi_idx];
        if (!cc.is_col_base || gi.col_span != 1U || col_track_is_definite(cc.share_col)) continue;
        const bool key_last_cg = !vert_wm ? false : cc.is_last;
        const auto& mx_arr = key_last_cg ? (cc.from_end ? col_last_end_max_base : col_last_start_max_base)
                                         : (cc.from_end ? col_end_max_base : col_start_max_base);
        const float group_max = mx_arr[cc.share_col];
        const float base_in_c = cc.base_from_edge;
        const float d_base = std::max(0.0F, group_max - base_in_c);
        const float item_il =
            vert_wm ? (b.border_box.height + b.margin.top + b.margin.bottom)
                    : (b.border_box.width + b.margin.left + b.margin.right);
        const GravityComputedStyleExt* iex_c = box_ext(tree, gi.box);
        float req_il = clamp_baseline_track_req(
            b, iex_c, model.cols[cc.share_col], !vert_wm, has_def_cols, col_avail, item_il, d_base);
        const bool has_explicit_def_col_cap =
            has_def_cols &&
            (vert_wm ? (cbox.style.height.unit == GRAVITY_LEN_PX ||
                        cbox.style.height.unit == GRAVITY_LEN_PERCENT ||
                        cbox.style.height.unit == GRAVITY_LEN_CALC)
                     : (cbox.style.width.unit == GRAVITY_LEN_PX ||
                        cbox.style.width.unit == GRAVITY_LEN_PERCENT ||
                        cbox.style.width.unit == GRAVITY_LEN_CALC));
        if (has_explicit_def_col_cap && cc.is_orth) {
            float other_cols_sum = model.col_gap * static_cast<float>(active_col_gaps);
            for (size_t c = 0U; c < num_cols; ++c) {
                if (!col_collapsed[c] && c != cc.share_col) other_cols_sum += col_widths[c];
            }
            req_il = std::min(req_il, std::max(col_widths[cc.share_col], col_avail - other_cols_sum));
        }
        if (req_il > col_widths[cc.share_col]) {
            col_widths[cc.share_col] = req_il;
            col_base_grew = true;
        }
    }
    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        const BoxRecord& b = tree->boxes[gi.box];
        const ColBaselineCache& cc = col_aligns[gi_idx];
        if (!cc.has_content_base || gi.col_span != 1U || col_track_is_definite(cc.content_share_col)) continue;
        const float item_il =
            vert_wm ? (b.border_box.height + b.margin.top + b.margin.bottom)
                    : (b.border_box.width + b.margin.left + b.margin.right);
        if (item_il > col_widths[cc.content_share_col]) {
            col_widths[cc.content_share_col] = item_il;
            col_base_grew = true;
        }
    }
    if (col_base_grew) {
        if (!vert_wm && is_shrink_wrap_grid) {
            size_t act_c = 0U;
            float used_cw = 0.0F;
            for (size_t c = 0U; c < num_cols; ++c) {
                if (col_collapsed[c]) continue;
                used_cw += col_widths[c];
                ++act_c;
            }
            if (act_c > 1U) used_cw += model.col_gap * static_cast<float>(act_c - 1U);
            if (cbox.style.max_width.unit == GRAVITY_LEN_PX) {
                const GravityEdgeSizes c_pad = resolve_edges_px(cbox.style.padding, content_width);
                const GravityEdgeSizes c_brd = resolve_edges_px(cbox.style.border_width, content_width);
                const float hchr = (cbox.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                       ? (c_pad.left + c_pad.right + c_brd.left + c_brd.right)
                                       : 0.0F;
                used_cw = std::min(used_cw, std::max(0.0F, cbox.style.max_width.value - hchr));
            }
            if (used_cw > content_width + kEps) {
                content_width = used_cw;
                tree->boxes[container].content_box.width = used_cw;
            }
        }
        finalize_col_positions(col_x);
    }

    if (row_base_grew || col_base_grew) {
        for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
            const GridPlacedItem& gi = model.placed[gi_idx];
            BoxRecord& b = tree->boxes[gi.box];
            GridAlignCache& ac = item_aligns[gi_idx];
            const float new_cw = span_width_cols(gi.col, gi.col_span);
            float tmp_rpos = 0.0F;
            float new_ch = 0.0F;
            span_row_bounds(gi.row, gi.row_span, tmp_rpos, new_ch);
            const float new_cell_x = vert_wm ? new_ch : new_cw;
            const float new_cell_y = vert_wm ? new_cw : new_ch;
            const GravityCssAlign x_align = vert_wm ? ac.a_align : ac.j_align;
            const GravityCssAlign y_align = vert_wm ? ac.j_align : ac.a_align;
            const bool item_auto_w =
                (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
            const bool item_auto_h =
                (b.style.height.unit == GRAVITY_LEN_AUTO || b.style.height.unit == GRAVITY_LEN_NONE);
            if (x_align == GRAVITY_ALIGN_STRETCH && item_auto_w && new_cell_x > ac.cell_w + kEps) {
                const float h_chr = b.padding.left + b.padding.right + b.border.left + b.border.right +
                                    b.margin.left + b.margin.right;
                const float str_w = clamp_dimension_box(tree, gi.box, true, std::max(0.0F, new_cell_x - h_chr),
                                                        b.style.min_width, b.style.max_width, new_cell_x, nullptr);
                if (str_w > b.content_box.width) {
                    const float grow_x = str_w - b.content_box.width;
                    const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
                    if (iex != nullptr && is_vertical_rl_order(iex->writing_mode)) {
                        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            shift_box_subtree(tree, ch, grow_x, 0.0F);
                        }
                    }
                    b.content_box.width = str_w;
                    update_border_box_from_content(b);
                }
            }
            if (!vert_wm && row_base_grew && is_pct_len(b.style.height) &&
                std::fabs(new_ch - ac.cell_h) > kEps) {
                const float pct_bh = resolve_length_px(b.style.height, new_ch, 0.0F);
                const float pct_ch = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                         ? std::max(0.0F, pct_bh - (b.padding.top + b.padding.bottom +
                                                                    b.border.top + b.border.bottom))
                                         : std::max(0.0F, pct_bh);
                const float clamped_ch = clamp_dimension_box(tree, gi.box, false, pct_ch,
                                                             b.style.min_height, b.style.max_height,
                                                             new_ch, nullptr);
                if (std::fabs(clamped_ch - b.content_box.height) > kEps) {
                    b.content_box.height = clamped_ch;
                    update_border_box_from_content(b);
                }
            }
            if (y_align == GRAVITY_ALIGN_STRETCH && item_auto_h && new_cell_y > ac.cell_h + kEps) {
                const float v_chr = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                                    b.margin.top + b.margin.bottom;
                const float str_h = clamp_dimension_box(tree, gi.box, false, std::max(0.0F, new_cell_y - v_chr),
                                                        b.style.min_height, b.style.max_height, new_cell_y, nullptr);
                if (str_h > b.content_box.height) {
                    b.content_box.height = str_h;
                    update_border_box_from_content(b);
                }
            }
            ac.cell_w = new_cell_x;
            ac.cell_h = new_cell_y;
        }
    }

    const bool col_rev_for_items = is_physical_axis_reversed(c_wm, cbox.style.direction, !vert_wm);
    auto compute_cell_axis_offset = [](float cell_span,
                                       float item_span,
                                       GravityCssAlign align,
                                       uint8_t flags,
                                       bool axis_rev) noexcept -> float {
        GravityCssAlign eff = align;
        if (eff == GRAVITY_ALIGN_STRETCH) eff = GRAVITY_ALIGN_FLEX_START;
        const bool use_rev = (flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) ? false : axis_rev;
        if (use_rev) {
            if (eff == GRAVITY_ALIGN_FLEX_START) eff = GRAVITY_ALIGN_FLEX_END;
            else if (eff == GRAVITY_ALIGN_FLEX_END) eff = GRAVITY_ALIGN_FLEX_START;
        }
        float off = 0.0F;
        if (eff == GRAVITY_ALIGN_CENTER) off = (cell_span - item_span) * kHalf;
        else if (eff == GRAVITY_ALIGN_FLEX_END) off = cell_span - item_span;
        if ((flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U && item_span > cell_span) {
            /* CSS Align 3 §5.4: safe overflow falls back to alignment container's start edge. */
            off = axis_rev ? (cell_span - item_span) : 0.0F;
        }
        return off;
    };
    const bool gl_dense = cbox.style.grid_auto_flow_dense;
    struct GlSpan { float s = 0.0F; float e = 0.0F; };
    std::vector<float> gl_col_cursor_y;
    std::vector<float> gl_row_cursor_x;
    std::vector<std::vector<GlSpan>> gl_col_spans;
    std::vector<std::vector<GlSpan>> gl_row_spans;
    if (gl_col_stack && !vert_wm) {
        gl_col_cursor_y.assign(num_cols, cbox.content_box.y);
        if (gl_dense) gl_col_spans.resize(num_cols);
    } else if (gl_row_stack && !vert_wm) {
        gl_row_cursor_x.assign(num_rows, cbox.content_box.x);
        if (gl_dense) gl_row_spans.resize(num_rows);
    }
    auto find_gl_dense_pos = [&](const std::vector<std::vector<GlSpan>>& occ,
                                 size_t track_start,
                                 size_t track_span,
                                 float origin,
                                 float item_size,
                                 float gap) -> float {
        float cand = origin;
        const size_t t_end = std::min(occ.size(), track_start + track_span);
        for (;;) {
            float push_to = cand;
            bool collided = false;
            const float cand_end = cand + item_size;
            for (size_t t = track_start; t < t_end; ++t) {
                for (const GlSpan& iv : occ[t]) {
                    /* Two items conflict if their gap-padded intervals overlap. */
                    if (cand < iv.e + gap - kEps && cand_end + gap > iv.s + kEps) {
                        push_to = std::max(push_to, iv.e + gap);
                        collided = true;
                    }
                }
            }
            if (!collided) return cand;
            cand = push_to;
        }
    };
    for (size_t gi_idx = 0U; gi_idx < model.placed.size(); ++gi_idx) {
        const GridPlacedItem& gi = model.placed[gi_idx];
        BoxRecord& b = tree->boxes[gi.box];
        const GravityComputedStyleExt* iex = box_ext(tree, gi.box);
        const GridAlignCache& ac = item_aligns[gi_idx];
        const ColBaselineCache& cc = col_aligns[gi_idx];
        size_t gl_chosen_col = gi.col;
        size_t gl_chosen_row = gi.row;
        float gl_dst_main = 0.0F;
        bool gl_has_placed_main = false;
            if (!gl_col_cursor_y.empty()) {
            const float item_tot_h = b.border_box.height + b.margin.top + b.margin.bottom;
            const size_t sp = std::min(std::max<size_t>(1U, gi.col_span), num_cols);
            const bool is_explicit_c = gi.has_explicit_col;
            if (!is_explicit_c) {
                float best_y = kInfinitySize;
                size_t best_c = 0U;
                for (size_t c = 0U; c + sp <= num_cols; ++c) {
                    bool any_coll = false;
                    for (size_t k = c; k < c + sp; ++k) {
                        if (col_collapsed[k]) { any_coll = true; break; }
                    }
                    if (any_coll) continue;
                    float cand_y = cbox.content_box.y;
                    if (gl_dense) {
                        cand_y = find_gl_dense_pos(gl_col_spans, c, sp, cbox.content_box.y,
                                                   item_tot_h, model.row_gap);
                    } else {
                        for (size_t k = c; k < c + sp; ++k) {
                            cand_y = std::max(cand_y, gl_col_cursor_y[k]);
                        }
                    }
                    if (cand_y < best_y - kEps) {
                        best_y = cand_y;
                        best_c = c;
                    }
                }
                gl_chosen_col = best_c;
                gl_dst_main = (best_y < kInfinitySize) ? best_y : cbox.content_box.y;
            } else {
                gl_chosen_col = std::min(gi.col, num_cols - sp);
                if (gl_dense) {
                    gl_dst_main = find_gl_dense_pos(gl_col_spans, gl_chosen_col, sp,
                                                    cbox.content_box.y, item_tot_h, model.row_gap);
                } else {
                    gl_dst_main = cbox.content_box.y;
                    for (size_t k = gl_chosen_col; k < gl_chosen_col + sp; ++k) {
                        gl_dst_main = std::max(gl_dst_main, gl_col_cursor_y[k]);
                    }
                }
            }
            const float end_y = gl_dst_main + item_tot_h;
            const float next_y = end_y + model.row_gap;
            for (size_t k = gl_chosen_col; k < gl_chosen_col + sp && k < num_cols; ++k) {
                gl_col_cursor_y[k] = std::max(gl_col_cursor_y[k], next_y);
                if (gl_dense) gl_col_spans[k].push_back(GlSpan{gl_dst_main, end_y});
            }
            gl_has_placed_main = true;
        } else if (!gl_row_cursor_x.empty()) {
            const float item_tot_w = b.border_box.width + b.margin.left + b.margin.right;
            const size_t sp = std::min(std::max<size_t>(1U, gi.row_span), num_rows);
            const bool is_explicit_r = gi.has_explicit_row;
            if (!is_explicit_r) {
                float best_x = kInfinitySize;
                size_t best_r = 0U;
                for (size_t r = 0U; r + sp <= num_rows; ++r) {
                    bool any_coll = false;
                    for (size_t k = r; k < r + sp; ++k) {
                        if (row_collapsed[k]) { any_coll = true; break; }
                    }
                    if (any_coll) continue;
                    float cand_x = cbox.content_box.x;
                    if (gl_dense) {
                        cand_x = find_gl_dense_pos(gl_row_spans, r, sp, cbox.content_box.x,
                                                   item_tot_w, model.col_gap);
                    } else {
                        for (size_t k = r; k < r + sp; ++k) {
                            cand_x = std::max(cand_x, gl_row_cursor_x[k]);
                        }
                    }
                    if (cand_x < best_x - kEps) {
                        best_x = cand_x;
                        best_r = r;
                    }
                }
                gl_chosen_row = best_r;
                gl_dst_main = (best_x < kInfinitySize) ? best_x : cbox.content_box.x;
            } else {
                gl_chosen_row = std::min(gi.row, num_rows - sp);
                if (gl_dense) {
                    gl_dst_main = find_gl_dense_pos(gl_row_spans, gl_chosen_row, sp,
                                                    cbox.content_box.x, item_tot_w, model.col_gap);
                } else {
                    gl_dst_main = cbox.content_box.x;
                    for (size_t k = gl_chosen_row; k < gl_chosen_row + sp; ++k) {
                        gl_dst_main = std::max(gl_dst_main, gl_row_cursor_x[k]);
                    }
                }
            }
            const float end_x = gl_dst_main + item_tot_w;
            const float next_x = end_x + model.col_gap;
            for (size_t k = gl_chosen_row; k < gl_chosen_row + sp && k < num_rows; ++k) {
                gl_row_cursor_x[k] = std::max(gl_row_cursor_x[k], next_x);
                if (gl_dense) gl_row_spans[k].push_back(GlSpan{gl_dst_main, end_x});
            }
            gl_has_placed_main = true;
        }
        float col_pos_start = 0.0F, col_pos_w = 0.0F;
        span_col_bounds(gl_chosen_col, gi.col_span, col_pos_start, col_pos_w);
        float row_pos_start = 0.0F, row_pos_w = 0.0F;
        span_row_bounds(gl_chosen_row, gi.row_span, row_pos_start, row_pos_w);
        const float cell_w = vert_wm ? row_pos_w : col_pos_w;
        const float cell_h = vert_wm ? col_pos_w : row_pos_w;
        const GravityCssWritingMode item_wm = (iex != nullptr) ? iex->writing_mode : c_wm;
        const bool x_self_rev = is_physical_axis_reversed(item_wm, b.style.direction, true);
        const bool y_self_rev = is_physical_axis_reversed(item_wm, b.style.direction, false);
        const bool x_axis_rev = vert_wm ? ((ac.a_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) ? x_self_rev : row_rev)
                                        : ((ac.j_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) ? x_self_rev : col_rev_for_items);
        const bool y_axis_rev = vert_wm ? ((ac.j_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) ? y_self_rev : col_rev_for_items)
                                        : ((ac.a_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) ? y_self_rev : false);

        const float item_w = b.border_box.width + b.margin.left + b.margin.right;
        const float item_h = b.border_box.height + b.margin.top + b.margin.bottom;
        const GravityCssAlign x_align = vert_wm ? ac.a_align : ac.j_align;
        const uint8_t x_flags = vert_wm ? ac.a_flags : ac.j_flags;
        const GravityCssAlign y_align = vert_wm ? ac.j_align : ac.a_align;
        const uint8_t y_flags = vert_wm ? ac.j_flags : ac.a_flags;

        float dx_cell = 0.0F;
        if (b.style.margin.left.unit == GRAVITY_LEN_AUTO && b.style.margin.right.unit == GRAVITY_LEN_AUTO) {
            dx_cell = std::max(0.0F, (cell_w - item_w) * kHalf);
        } else if (b.style.margin.left.unit == GRAVITY_LEN_AUTO) {
            dx_cell = std::max(0.0F, cell_w - item_w);
        } else if (b.style.margin.right.unit == GRAVITY_LEN_AUTO) {
            dx_cell = 0.0F;
        } else if (vert_wm && ac.is_baseline) {
            const uint32_t group_cnt =
                ac.row_from_end ? first_row_end_base_cnt[ac.share_row]
                                : first_row_base_cnt[ac.share_row];
            if (group_cnt <= 1U && ac.is_orth_baseline) {
                const GravityCssAlign fb_align =
                    ac.is_last_baseline ? GRAVITY_ALIGN_FLEX_END : GRAVITY_ALIGN_FLEX_START;
                dx_cell = compute_cell_axis_offset(cell_w, item_w, fb_align, x_flags, x_self_rev);
            } else {
                const float row_delta =
                    ac.row_from_end ? (row_rev ? (row_y[gi.row] - row_y[ac.share_row]) : 0.0F)
                                    : (row_rev ? (row_y[ac.share_row] - row_y[gi.row])
                                               : (row_y[gi.row] - row_y[ac.share_row]));
                const float base_in_share_row = row_delta + ac.baseline_from_item_top;
                const float group_max =
                    ac.row_from_end ? first_row_end_max_base[ac.share_row]
                                    : first_row_max_base[ac.share_row];
                const float d_base = std::max(0.0F, group_max - base_in_share_row);
                dx_cell = ac.row_from_end ? ((cell_w - item_w) - d_base) : d_base;
            }
        } else if (!vert_wm && cc.is_col_base) {
            const float c_delta =
                cc.from_end ? (p_col_rev_sg ? (col_x[gi.col] - col_x[cc.share_col]) : 0.0F)
                            : (p_col_rev_sg ? (col_x[cc.share_col] - col_x[gi.col])
                                            : (col_x[gi.col] - col_x[cc.share_col]));
            const float base_in_col = c_delta + cc.base_from_edge;
            const auto& mx_arr = cc.from_end ? col_end_max_base : col_start_max_base;
            const float d_base = std::max(0.0F, mx_arr[cc.share_col] - base_in_col);
            dx_cell = cc.from_end ? ((cell_w - item_w) - d_base) : d_base;
        } else {
            dx_cell = compute_cell_axis_offset(cell_w, item_w, x_align, x_flags, x_axis_rev);
        }

        float dy_cell = 0.0F;
        if (b.style.margin.top.unit == GRAVITY_LEN_AUTO && b.style.margin.bottom.unit == GRAVITY_LEN_AUTO) {
            dy_cell = std::max(0.0F, (cell_h - item_h) * kHalf);
        } else if (b.style.margin.top.unit == GRAVITY_LEN_AUTO) {
            dy_cell = std::max(0.0F, cell_h - item_h);
        } else if (b.style.margin.bottom.unit == GRAVITY_LEN_AUTO) {
            dy_cell = 0.0F;
        } else if (!vert_wm && ac.is_baseline) {
            const float base_in_share_row =
                ac.is_last_baseline
                    ? ac.baseline_from_item_top
                    : ((row_y[gi.row] - row_y[ac.share_row]) + ac.baseline_from_item_top);
            const float group_max =
                ac.is_last_baseline ? last_row_max_base[ac.share_row]
                                    : first_row_max_base[ac.share_row];
            const float d_base = std::max(0.0F, group_max - base_in_share_row);
            dy_cell = ac.is_last_baseline ? ((cell_h - item_h) - d_base) : d_base;
        } else if (vert_wm && cc.is_col_base) {
            const float base_in_col = cc.base_from_edge;
            const auto& mx_arr = cc.is_last ? col_last_start_max_base : col_start_max_base;
            const float d_base = std::max(0.0F, mx_arr[cc.share_col] - base_in_col);
            dy_cell = cc.is_last ? ((cell_h - item_h) - d_base) : d_base;
        } else {
            dy_cell = compute_cell_axis_offset(cell_h, item_h, y_align, y_flags, y_axis_rev);
        }

        const float placed_x = vert_wm ? row_pos_start : col_pos_start;
        const float placed_y = vert_wm ? col_pos_start : row_pos_start;
        float dst_x = placed_x + dx_cell + b.margin.left;
        float dst_y = placed_y + dy_cell + b.margin.top;
        if (gl_has_placed_main && !gl_col_cursor_y.empty()) {
            dst_y = gl_dst_main + b.margin.top;
        } else if (gl_has_placed_main && !gl_row_cursor_x.empty()) {
            dst_x = gl_dst_main + b.margin.left;
        }
        shift_box_subtree(tree, gi.box, dst_x - b.border_box.x, dst_y - b.border_box.y);
        tree->boxes[gi.box].is_visual_first_flex_line = (gi.row == 0U);
        tree->boxes[gi.box].is_visual_last_flex_line = (gi.row + gi.row_span >= num_rows);
        if (b.style.position == GRAVITY_POSITION_RELATIVE) {
            float rx = 0.0F;
            float ry = 0.0F;
            compute_relative_inset_offset(tree, gi.box, cell_w, cell_h,
                                          cbox.style.direction == GRAVITY_DIRECTION_RTL, rx, ry);
            shift_box_subtree(tree, gi.box, rx, ry);
        }
    }

    if ((!gl_col_cursor_y.empty() || !gl_row_cursor_x.empty()) && styles != nullptr &&
        cbox.dom_node != GRAVITY_NODE_INVALID) {
        const uint8_t gl_dir = gravity_css_grid_lanes_direction(styles, cbox.dom_node);
        const bool gl_fill_rev = (gl_dir & GRAVITY_GRID_LANES_DIR_FILL_REVERSE) != 0U;
        const bool gl_track_rev = (gl_dir & GRAVITY_GRID_LANES_DIR_TRACK_REVERSE) != 0U;
        if (gl_fill_rev || gl_track_rev) {
            if (!gl_col_cursor_y.empty()) {
                float max_gl_y = cbox.content_box.y;
                for (const float cyv : gl_col_cursor_y) max_gl_y = std::max(max_gl_y, cyv);
                const float span_h =
                    model.placed.empty() ? 0.0F : std::max(0.0F, (max_gl_y - model.row_gap) - cbox.content_box.y);
                float tracks_w = model.col_gap * static_cast<float>(active_col_gaps);
                for (size_t c = 0U; c < num_cols; ++c) {
                    if (!col_collapsed[c]) tracks_w += col_widths[c];
                }
                for (const GridPlacedItem& gi : model.placed) {
                    BoxRecord& ib = tree->boxes[gi.box];
                    float dx = 0.0F;
                    float dy = 0.0F;
                    if (gl_track_rev && tracks_w > kEps) {
                        const float rel_x = (ib.border_box.x - ib.margin.left) - cbox.content_box.x;
                        const float item_tot_w = ib.border_box.width + ib.margin.left + ib.margin.right;
                        dx = (tracks_w - rel_x - item_tot_w) - rel_x;
                    }
                    if (gl_fill_rev && span_h > kEps) {
                        const float rel_y = (ib.border_box.y - ib.margin.top) - cbox.content_box.y;
                        const float item_tot_h = ib.border_box.height + ib.margin.top + ib.margin.bottom;
                        dy = (span_h - rel_y - item_tot_h) - rel_y;
                    }
                    if (std::fabs(dx) > kEps || std::fabs(dy) > kEps) {
                        shift_box_subtree(tree, gi.box, dx, dy);
                    }
                }
            } else if (!gl_row_cursor_x.empty()) {
                float max_gl_x = cbox.content_box.x;
                for (const float rxv : gl_row_cursor_x) max_gl_x = std::max(max_gl_x, rxv);
                const float used_w =
                    model.placed.empty() ? 0.0F : std::max(0.0F, (max_gl_x - model.col_gap) - cbox.content_box.x);
                const float span_w = (cbox.style.width.unit != GRAVITY_LEN_AUTO &&
                                      cbox.style.width.unit != GRAVITY_LEN_NONE)
                                         ? std::max(used_w, content_width)
                                         : used_w;
                float tracks_h = model.row_gap * static_cast<float>(active_row_gaps);
                for (size_t r = 0U; r < num_rows; ++r) {
                    if (!row_collapsed[r]) tracks_h += row_heights[r];
                }
                for (const GridPlacedItem& gi : model.placed) {
                    BoxRecord& ib = tree->boxes[gi.box];
                    float dx = 0.0F;
                    float dy = 0.0F;
                    if (gl_track_rev && tracks_h > kEps) {
                        const float rel_y = (ib.border_box.y - ib.margin.top) - cbox.content_box.y;
                        const float item_tot_h = ib.border_box.height + ib.margin.top + ib.margin.bottom;
                        dy = (tracks_h - rel_y - item_tot_h) - rel_y;
                    }
                    if (gl_fill_rev && span_w > kEps) {
                        const float rel_x = (ib.border_box.x - ib.margin.left) - cbox.content_box.x;
                        const float item_tot_w = ib.border_box.width + ib.margin.left + ib.margin.right;
                        dx = (span_w - rel_x - item_tot_w) - rel_x;
                    }
                    if (std::fabs(dx) > kEps || std::fabs(dy) > kEps) {
                        shift_box_subtree(tree, gi.box, dx, dy);
                    }
                }
            }
        }
    }

    if (grid_y_contained && !orig_grid_def_h) {
        out_used_height = grid_contained_h;
    } else if (!gl_col_cursor_y.empty()) {
        float max_gl_y = cbox.content_box.y;
        for (const float cyv : gl_col_cursor_y) max_gl_y = std::max(max_gl_y, cyv);
        out_used_height =
            model.placed.empty() ? 0.0F : std::max(0.0F, (max_gl_y - model.row_gap) - cbox.content_box.y);
    } else if (vert_wm) {
        float used_col_h = model.col_gap * static_cast<float>(active_col_gaps);
        for (const float cw : col_widths) used_col_h += cw;
        out_used_height = used_col_h;
    } else {
        out_used_height =
            indef_pct_row_gap
                ? total_tracks_h
                : (row_y.empty() ? 0.0F : (row_y.back() + row_heights.back() - cbox.content_box.y));
        if (!has_def_rows && indef_resolved_total_h > 0.0F) {
            out_used_height = indef_resolved_total_h;
        }
    }
    const bool has_cols_res = (model.explicit_col_count > 0U || !model.placed.empty());
    const bool has_rows_res = (model.explicit_row_count > 0U || !model.placed.empty());
    const bool sg_keep_cols = (vert_wm && model.subgrid_cols_active);
    const bool sg_keep_rows = (vert_wm && model.subgrid_rows_active);
    tree->boxes[container].resolved_grid_cols =
        sg_keep_cols ? (has_cols_res ? col_widths : std::vector<float>{})
                     : (vert_wm ? (has_rows_res ? row_heights : std::vector<float>{})
                                : (has_cols_res ? col_widths : std::vector<float>{}));
    tree->boxes[container].resolved_grid_rows =
        sg_keep_rows ? (has_rows_res ? row_heights : std::vector<float>{})
                     : (vert_wm ? (has_cols_res ? col_widths : std::vector<float>{})
                                : (has_rows_res ? row_heights : std::vector<float>{}));
    const size_t col_exp_off = static_cast<size_t>(std::max(0, model.explicit_col_offset));
    const size_t row_exp_off = static_cast<size_t>(std::max(0, model.explicit_row_offset));
    tree->boxes[container].resolved_grid_col_explicit_offset = vert_wm ? row_exp_off : col_exp_off;
    tree->boxes[container].resolved_grid_row_explicit_offset = vert_wm ? col_exp_off : row_exp_off;
    tree->boxes[container].resolved_grid_col_explicit_count =
        vert_wm ? model.explicit_row_count : model.explicit_col_count;
    tree->boxes[container].resolved_grid_row_explicit_count =
        vert_wm ? model.explicit_col_count : model.explicit_row_count;
    {
        float min_left = cbox.content_box.x;
        float max_right = cbox.content_box.x + content_width;
        float max_bottom = cbox.content_box.y + out_used_height;
        for (const GridPlacedItem& gi : model.placed) {
            const BoxRecord& ib = tree->boxes[gi.box];
            if (col_rev_for_items && !gl_row_cursor_x.empty()) {
                min_left = std::min(min_left, ib.border_box.x - ib.margin.left);
            }
            max_right = std::max(max_right, ib.border_box.x + ib.border_box.width + ib.margin.right);
            max_bottom = std::max(max_bottom, ib.border_box.y + ib.border_box.height + ib.margin.bottom);
        }
        if (col_rev_for_items && !gl_row_cursor_x.empty()) {
            /* CSS Overflow §3 / Grid Lanes L3 §7: RTL row grid-lanes overflows in the
             * inline-end direction (to the left) so scrollable overflow covers the full
             * stacking range plus end padding. */
            float gl_max_stack_w = 0.0F;
            for (const float rxv : gl_row_cursor_x) {
                gl_max_stack_w = std::max(gl_max_stack_w, (rxv - model.col_gap) - cbox.content_box.x);
            }
            tree->boxes[container].scroll_width =
                std::max({content_width, max_right - min_left, gl_max_stack_w});
        } else {
            tree->boxes[container].scroll_width = std::max(content_width, max_right - cbox.content_box.x);
        }
        tree->boxes[container].scroll_height = std::max(out_used_height, max_bottom - cbox.content_box.y);
        apply_transformed_scrollable_overflow(tree, container, content_width,
                                              has_definite_height ? content_height : out_used_height, false);
    }

    /* Direct abspos children of the grid container (CSS Grid §10.1 & §10.2) */
    const bool grid_is_fixed_cb =
        cbox.style.transform.has_transform ||
        (cex != nullptr &&
         (cex->transform_3d.has_3d || cex->transform_3d.has_pct_translate ||
          cex->has_scale || cex->has_rotate || cex->will_change_cb || cex->has_filter_effect ||
          (cex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
    const bool grid_is_oof_cb =
        (cbox.style.position != GRAVITY_POSITION_STATIC || grid_is_fixed_cb);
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
            const bool is_abs = (ob.style.position == GRAVITY_POSITION_ABSOLUTE);
            const bool is_fix = (ob.style.position == GRAVITY_POSITION_FIXED);
            if ((!is_abs && !(is_fix && grid_is_fixed_cb)) || ob.parent == container) continue;
            auto has_named_placement = [&](bool is_col, bool is_end) noexcept -> bool {
                GravityCssGridPlacementToken tok{};
                return gravity_css_grid_placement_spec(styles, ob.dom_node, is_col, is_end, &tok) &&
                       tok.ident_len > 0U;
            };
            const bool has_placement = (ob.style.grid_col_start != 0 || ob.style.grid_col_end != 0 ||
                                        ob.style.grid_row_start != 0 || ob.style.grid_row_end != 0 ||
                                        has_named_placement(true, false) || has_named_placement(true, true) ||
                                        has_named_placement(false, false) || has_named_placement(false, true));
            if (!has_placement) continue;
            GravityBoxId cb_anc = GRAVITY_BOX_INVALID;
            for (GravityBoxId p = ob.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
                const BoxRecord& pb = tree->boxes[p];
                const GravityComputedStyleExt* pex = box_ext(tree, p);
                const bool p_fixed_cb =
                    pb.style.transform.has_transform ||
                    (pex != nullptr &&
                     (pex->transform_3d.has_3d || pex->transform_3d.has_pct_translate ||
                      pex->has_scale || pex->has_rotate || pex->will_change_cb ||
                      pex->has_filter_effect ||
                      (pex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
                if (p_fixed_cb || (!is_fix && pb.style.position != GRAVITY_POSITION_STATIC)) {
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
        if (ob.style.position == GRAVITY_POSITION_FIXED && !grid_is_fixed_cb) continue;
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

        auto resolve_oof_range = [](int32_t raw_start, int32_t raw_end, bool end_is_span,
                                    bool start_is_abs, bool end_is_abs,
                                    size_t raw_explicit_count, int32_t explicit_offset,
                                    size_t track_count, size_t& out_s, bool& out_vs,
                                    size_t& out_e, bool& out_ve) noexcept {
            const int32_t line_end = static_cast<int32_t>(raw_explicit_count) + 1;
            auto to_shifted_idx = [&](int32_t raw, bool is_abs, size_t& out_i) noexcept -> bool {
                int32_t line = raw;
                if (line < 0 && !is_abs) line = line_end + line + 1;
                const int32_t shifted = (line - 1) + explicit_offset;
                if (shifted < 0 || static_cast<size_t>(shifted) > track_count) return false;
                out_i = static_cast<size_t>(shifted);
                return true;
            };
            if (!end_is_span && (start_is_abs || raw_start > 0) && (end_is_abs || raw_end > 0) &&
                raw_start != 0 && raw_end != 0 && raw_start > raw_end) {
                std::swap(raw_start, raw_end);
                std::swap(start_is_abs, end_is_abs);
            }
            out_s = 0U;
            out_e = track_count;
            out_vs = (raw_start != 0) && to_shifted_idx(raw_start, start_is_abs, out_s);
            out_ve = false;
            if (end_is_span && raw_end < 0) {
                const size_t sp = static_cast<size_t>(-raw_end);
                if (out_vs && out_s + sp <= track_count) {
                    out_e = out_s + sp;
                    out_ve = true;
                }
            } else if (raw_end != 0) {
                out_ve = to_shifted_idx(raw_end, end_is_abs, out_e);
            }
        };
        const bool grid_col_rev = is_physical_axis_reversed(c_wm, cbox.style.direction, !vert_wm);
        auto resolve_oof_axis = [&](int32_t raw_start, int32_t raw_end, bool end_is_span,
                                    bool start_is_abs, bool end_is_abs,
                                    size_t explicit_cnt, int32_t explicit_off,
                                    size_t track_cnt, const std::vector<float>& t_pos,
                                    const std::vector<float>& t_sizes, bool t_rev,
                                    float c_orig, float c_span,
                                    float p_orig, float p_span,
                                    bool is_subgrid_axis,
                                    bool has_track_spec,
                                    float& out_s, float& out_len) {
            out_s = p_orig;
            out_len = p_span;
            if (!has_track_spec) return;
            if (track_cnt == 0U) {
                /* CSS Grid L2 §9.4: in an empty grid, line 1 lies at the content-box start edge. */
                const float c_end_pos = c_orig;
                const float p_end_pos = p_orig + p_span;
                const bool s_is_one = (raw_start == 1 || (explicit_cnt == 0U && raw_start == -1));
                const bool e_is_one = (!end_is_span && (raw_end == 1 || (explicit_cnt == 0U && raw_end == -1)));
                if (s_is_one && e_is_one) {
                    out_s = c_end_pos;
                    out_len = 0.0F;
                } else if (s_is_one) {
                    out_s = t_rev ? p_orig : c_end_pos;
                    out_len = std::max(0.0F, t_rev ? (c_orig + c_span - p_orig) : (p_end_pos - c_end_pos));
                } else if (e_is_one) {
                    out_s = t_rev ? (c_orig + c_span) : p_orig;
                    out_len = std::max(0.0F, t_rev ? (p_end_pos - (c_orig + c_span)) : (c_end_pos - p_orig));
                }
                return;
            }
            size_t s = 0U;
            size_t e = track_cnt;
            bool valid_s = false;
            bool valid_e = false;
            resolve_oof_range(raw_start, raw_end, end_is_span, start_is_abs, end_is_abs,
                              explicit_cnt, explicit_off, track_cnt, s, valid_s, e, valid_e);
            if (!valid_s && !valid_e) return;
            const float line0_pos =
                is_subgrid_axis ? (t_rev ? (c_orig + c_span) : c_orig)
                                : (t_rev ? (t_pos[0] + t_sizes[0]) : t_pos[0]);
            const float lineN_pos =
                is_subgrid_axis ? (t_rev ? c_orig : (c_orig + c_span))
                                : (t_rev ? t_pos[track_cnt - 1U]
                                         : (t_pos[track_cnt - 1U] + t_sizes[track_cnt - 1U]));
            if (valid_s && valid_e && e > s) {
                const size_t i0 = std::min(s, track_cnt - 1U);
                const size_t i1 = std::min(track_cnt - 1U, e - 1U);
                float lo = std::min(t_pos[i0], t_pos[i1]);
                float hi = std::max(t_pos[i0] + t_sizes[i0], t_pos[i1] + t_sizes[i1]);
                if (is_subgrid_axis) {
                    if (s == 0U) {
                        if (t_rev) hi = c_orig + c_span;
                        else lo = c_orig;
                    }
                    if (e == track_cnt) {
                        if (t_rev) lo = c_orig;
                        else hi = c_orig + c_span;
                    }
                }
                out_s = lo;
                out_len = std::max(0.0F, hi - lo);
            } else if (valid_s && !valid_e) {
                const size_t i0 = std::min(s, track_cnt - 1U);
                if (s == track_cnt) {
                    if (t_rev) {
                        out_s = p_orig;
                        out_len = std::max(0.0F, lineN_pos - p_orig);
                    } else {
                        out_s = lineN_pos;
                        out_len = std::max(0.0F, (p_orig + p_span) - out_s);
                    }
                } else if (t_rev) {
                    const float line_end = t_pos[i0] + t_sizes[i0];
                    out_s = p_orig;
                    out_len = std::max(0.0F, line_end - p_orig);
                } else {
                    out_s = t_pos[i0];
                    out_len = std::max(0.0F, (p_orig + p_span) - t_pos[i0]);
                }
            } else if (!valid_s && valid_e) {
                if (e == 0U) {
                    if (t_rev) {
                        out_s = line0_pos;
                        out_len = std::max(0.0F, (p_orig + p_span) - out_s);
                    } else {
                        out_s = p_orig;
                        out_len = std::max(0.0F, line0_pos - p_orig);
                    }
                } else {
                    const size_t i_end = std::min(e, track_cnt);
                    if (t_rev) {
                        const float line_end = (i_end < track_cnt)
                                                   ? t_pos[i_end - 1U]
                                                   : lineN_pos;
                        out_s = line_end;
                        out_len = std::max(0.0F, (p_orig + p_span) - line_end);
                    } else {
                        const float line_start = (i_end < track_cnt)
                                                     ? (t_pos[i_end - 1U] + t_sizes[i_end - 1U])
                                                     : lineN_pos;
                        out_s = p_orig;
                        out_len = std::max(0.0F, line_start - p_orig);
                    }
                }
            } else {
                const size_t i0 = std::min(s, track_cnt - 1U);
                out_s = t_pos[i0];
                out_len = t_sizes[i0];
            }
        };
        int32_t oof_cs = ob.style.grid_col_start;
        int32_t oof_ce = ob.style.grid_col_end;
        bool oof_c_span = oex != nullptr ? oex->grid_col_end_is_span : (ob.style.grid_col_end < 0);
        bool oof_cs_abs = false;
        bool oof_ce_abs = false;
        resolve_grid_axis_line_placement(styles, ob.dom_node, true, model.explicit_col_count,
                                         model.col_line_names, oof_cs, oof_ce, oof_c_span,
                                         oof_cs, oof_ce, oof_c_span, &oof_cs_abs, &oof_ce_abs);
        int32_t oof_rs = ob.style.grid_row_start;
        int32_t oof_re = ob.style.grid_row_end;
        bool oof_r_span = oex != nullptr ? oex->grid_row_end_is_span : (ob.style.grid_row_end < 0);
        bool oof_rs_abs = false;
        bool oof_re_abs = false;
        resolve_grid_axis_line_placement(styles, ob.dom_node, false, model.explicit_row_count,
                                         model.row_line_names, oof_rs, oof_re, oof_r_span,
                                         oof_rs, oof_re, oof_r_span, &oof_rs_abs, &oof_re_abs);
        const bool oof_has_c = (oof_cs != 0 || oof_ce != 0);
        const bool oof_has_r = (oof_rs != 0 || oof_re != 0);
        float c_area_s = 0.0F, c_area_len = 0.0F;
        resolve_oof_axis(oof_cs, oof_ce, oof_c_span, oof_cs_abs, oof_ce_abs,
                         model.explicit_col_count, model.explicit_col_offset, num_cols,
                         col_x, col_widths, grid_col_rev,
                         vert_wm ? cbox.content_box.y : cbox.content_box.x,
                         vert_wm ? grid_content_h : content_width,
                         vert_wm ? pad_box_y : pad_box_x,
                         vert_wm ? pad_box_h : pad_box_w,
                         model.subgrid_cols_active,
                         oof_has_c, c_area_s, c_area_len);
        float r_area_s = 0.0F, r_area_len = 0.0F;
        if (!vert_wm && gl_col_stack && oof_has_r) {
            /* CSS Grid Lanes L3 §7: stacking-axis lines 1 and -1 bound the stacking range
             * regardless of any track template on the stacking axis. */
            const float stack_end = cbox.content_box.y + out_used_height;
            const float s_edge = (oof_rs == 1) ? cbox.content_box.y
                                               : ((oof_rs == -1) ? stack_end : pad_box_y);
            const float e_edge = (!oof_r_span && oof_re == -1) ? stack_end
                                                               : ((!oof_r_span && oof_re == 1) ? cbox.content_box.y
                                                                                               : (pad_box_y + pad_box_h));
            r_area_s = std::min(s_edge, e_edge);
            r_area_len = std::max(0.0F, std::fabs(e_edge - s_edge));
        } else {
            resolve_oof_axis(oof_rs, oof_re, oof_r_span, oof_rs_abs, oof_re_abs,
                             model.explicit_row_count, model.explicit_row_offset, num_rows,
                             row_y, row_heights, row_rev,
                             vert_wm ? cbox.content_box.x : cbox.content_box.y,
                             vert_wm ? content_width : grid_content_h,
                             vert_wm ? pad_box_x : pad_box_y,
                             vert_wm ? pad_box_w : pad_box_h,
                             model.subgrid_rows_active,
                             oof_has_r, r_area_s, r_area_len);
        }
        const float area_x = vert_wm ? r_area_s : c_area_s;
        const float area_w = vert_wm ? r_area_len : c_area_len;
        const float area_y = vert_wm ? c_area_s : r_area_s;
        const float area_h = vert_wm ? c_area_len : r_area_len;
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
