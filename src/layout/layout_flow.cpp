#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kFlowEps = 0.01F;
constexpr uint32_t kBidiHebrewStart = 0x0590U;
constexpr uint32_t kBidiMiscEnd = 0x08FFU;
constexpr uint32_t kBidiPresAStart = 0xFB50U;
constexpr uint32_t kBidiPresAEnd = 0xFDFFU;
constexpr uint32_t kBidiPresBStart = 0xFE70U;
constexpr uint32_t kBidiPresBEnd = 0xFEFFU;
constexpr uint32_t kCjkBreakStart = 0x2E80U;
constexpr uint32_t kCjkBreakEnd = 0xFAFFU;
constexpr uint32_t kZeroWidthSpace = 0x200BU;

size_t utf8_decode_one(std::string_view s, size_t i, uint32_t& out_cp) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    if (b < 0x80U) {
        out_cp = b;
        return 1U;
    }
    if ((b & 0xE0U) == 0xC0U && i + 1U < s.size()) {
        out_cp = ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i + 1U]) & 0x3FU);
        return 2U;
    }
    if ((b & 0xF0U) == 0xE0U && i + 2U < s.size()) {
        out_cp = ((b & 0x0FU) << 12U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 2U]) & 0x3FU);
        return 3U;
    }
    if ((b & 0xF8U) == 0xF0U && i + 3U < s.size()) {
        out_cp = ((b & 0x07U) << 18U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 12U) |
                 ((static_cast<uint8_t>(s[i + 2U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 3U]) & 0x3FU);
        return 4U;
    }
    out_cp = b;
    return 1U;
}

bool is_strong_rtl_cp(uint32_t cp) noexcept {
    return (cp >= kBidiHebrewStart && cp <= kBidiMiscEnd) ||
           (cp >= kBidiPresAStart && cp <= kBidiPresAEnd) ||
           (cp >= kBidiPresBStart && cp <= kBidiPresBEnd);
}

bool is_strong_ltr_cp(uint32_t cp) noexcept {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
           (cp >= 0x00C0U && cp <= 0x02AFU) || (cp >= 0x0370U && cp <= 0x052FU);
}

bool contains_rtl_utf8(std::string_view s) noexcept {
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t cp = 0U;
        const size_t step = utf8_decode_one(s, i, cp);
        if (is_strong_rtl_cp(cp)) return true;
        i += step;
    }
    return false;
}

std::string reverse_utf8_codepoints(std::string_view s) {
    std::vector<std::string_view> cps;
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t dummy = 0U;
        const size_t step = utf8_decode_one(s, i, dummy);
        cps.push_back(s.substr(i, step));
        i += step;
    }
    std::string out;
    out.reserve(s.size());
    for (auto it = cps.rbegin(); it != cps.rend(); ++it) {
        out.append(*it);
    }
    return out;
}

struct LinePiece {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    std::string fragment;
    float width = 0.0F;
    float height = 0.0F;
    bool is_rtl = false;
    bool is_atomic = false;
    bool is_oof_marker = false;
    bool is_space = false;
    bool bidi_override = false;
    uint8_t bidi_level = 0U;
};

bool is_atomic_inline_box(const BoxRecord& b) noexcept {
    if (b.kind == GRAVITY_BOX_INLINE_BLOCK) return true;
    if ((b.kind == GRAVITY_BOX_FLEX || b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_TABLE) &&
        is_inline_display(b.style.display)) {
        return true;
    }
    return false;
}

void tokenize_inline_pieces(GravityLayoutTree* tree,
                            const GravityStyleTree* styles,
                            GravityBoxId box,
                            float avail_width,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            FloatTracker* inherited_floats,
                            std::vector<LinePiece>& out_pieces) {
    const BoxRecord& b = tree->boxes[box];
    if (is_out_of_flow(b)) {
        tree->deferred_oof_boxes.push_back(box);
        out_pieces.push_back(LinePiece{box, "", 0.0F, 0.0F, false, false, true, false, false, 0U});
        return;
    }
    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityComputedStyleExt* ex = box_ext(tree, box);
        const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
        const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
        const bool bidi_ov = ex != nullptr && ex->unicode_bidi_override;
        const std::string& txt = b.text;
        const bool text_has_rtl = contains_rtl_utf8(txt);

        auto measure_frag = [&](std::string_view frag) -> float {
            float w = 0.0F;
            if (opts.shaping_port.shape_run != nullptr) {
                const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) ||
                                      contains_rtl_utf8(frag);
                opts.shaping_port.shape_run(
                    frag.data(), frag.size(), b.style.font_size_px, b.style.font_weight,
                    rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, &w,
                    opts.shaping_port.user_ctx);
                if (ls != 0.0F && frag.size() > 1U) {
                    w += ls * static_cast<float>(frag.size() - 1U);
                }
            } else {
                w = measure_text(opts, frag, b.style.font_size_px, b.style.font_weight, ls, ws)
                        .width_px;
            }
            return w;
        };

        if (b.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP) {
            std::string frag = bidi_ov && b.style.direction == GRAVITY_DIRECTION_RTL
                                   ? reverse_utf8_codepoints(txt)
                                   : txt;
            const bool rtl_piece =
                (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(frag);
            out_pieces.push_back(LinePiece{box, frag, measure_frag(frag), b.style.line_height_px,
                                           rtl_piece, false, false, false, bidi_ov,
                                           static_cast<uint8_t>(rtl_piece ? 1U : 0U)});
            return;
        }

        size_t i = 0U;
        while (i < txt.size()) {
            if (txt[i] == '\n') {
                out_pieces.push_back(
                    LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false, false, bidi_ov, 0U});
                ++i;
                continue;
            }
            const size_t s = i;
            if (txt[i] == ' ' || txt[i] == '\t') {
                ++i;
                const std::string_view frag(txt.data() + s, i - s);
                const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                out_pieces.push_back(LinePiece{box, std::string(frag), measure_frag(frag),
                                               b.style.line_height_px, rtl_p, false, false, true,
                                               bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U)});
                continue;
            }

            /* UAX #14 break chunk: stops before whitespace, ZWSP, after '-', or per CJK ideograph */
            while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') {
                uint32_t cp = 0U;
                const size_t step = utf8_decode_one(txt, i, cp);
                if (cp == kZeroWidthSpace) {
                    if (i == s) i += step;
                    break;
                }
                if (cp >= kCjkBreakStart && cp <= kCjkBreakEnd) {
                    if (i > s) break;
                    i += step;
                    break;
                }
                if (cp == '-') {
                    i += step;
                    break;
                }
                i += step;
            }
            std::string_view raw_frag(txt.data() + s, i - s);
            if (raw_frag.size() == 3U) {
                uint32_t cp = 0U;
                utf8_decode_one(raw_frag, 0U, cp);
                if (cp == kZeroWidthSpace) continue;
            }
            const bool rtl_piece =
                (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(raw_frag);
            std::string frag = (bidi_ov && b.style.direction == GRAVITY_DIRECTION_RTL)
                                   ? reverse_utf8_codepoints(raw_frag)
                                   : std::string(raw_frag);
            uint8_t lvl = 0U;
            if (b.style.direction == GRAVITY_DIRECTION_RTL) {
                uint32_t first_cp = 0U;
                (void)utf8_decode_one(frag, 0U, first_cp);
                lvl = (!bidi_ov && text_has_rtl && !contains_rtl_utf8(frag) && is_strong_ltr_cp(first_cp))
                          ? 2U
                          : 1U;
            } else if (contains_rtl_utf8(frag)) {
                lvl = 1U;
            }
            out_pieces.push_back(LinePiece{box, frag, measure_frag(frag), b.style.line_height_px,
                                           rtl_piece, false, false, false, bidi_ov, lvl});
        }
        return;
    }

    if (is_atomic_inline_box(b)) {
        tree->boxes[box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        layout_box_node(tree, styles, box, avail_width, 0.0F, true, opts, depth + 1U,
                        inherited_floats, 0.0F, nullptr);
        const BoxRecord& after = tree->boxes[box];
        const float tot_w = after.border_box.width + after.margin.left + after.margin.right;
        const float tot_h = after.border_box.height + after.margin.top + after.margin.bottom;
        out_pieces.push_back(LinePiece{box, "", tot_w, tot_h,
                                       after.style.direction == GRAVITY_DIRECTION_RTL, true, false,
                                       false, false,
                                       static_cast<uint8_t>(after.style.direction == GRAVITY_DIRECTION_RTL ? 1U : 0U)});
        return;
    }

    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        tokenize_inline_pieces(tree, styles, ch, avail_width, opts, depth, inherited_floats, out_pieces);
    }
}

void resolve_horizontal_block_constraints(GravityLayoutTree* tree,
                                          GravityBoxId box_id,
                                          float container_content_width,
                                          bool has_definite_width,
                                          float definite_content_height = -1.0F) noexcept {
    BoxRecord& b = tree->boxes[box_id];
    b.padding = resolve_edges_px(b.style.padding, container_content_width);
    b.border = resolve_edges_px(b.style.border_width, container_content_width);
    b.margin = resolve_edges_px(b.style.margin, container_content_width);

    const GravityComputedStyleExt* ex = box_ext(tree, box_id);
    const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
    const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
    const bool width_auto = (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
    const float intr_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((b.has_intrinsic_hint && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                   ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                   : 0.0F);
    const bool use_ratio_for_width =
        width_auto && definite_content_height >= 0.0F && (!has_definite_width || b.has_intrinsic_hint) &&
        intr_ratio > 0.0F;
    const bool is_intr_kw =
        (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT || b.style.width.unit == GRAVITY_LEN_MAX_CONTENT);
    const IntrinsicSizes intr =
        (is_intr_kw || (!has_definite_width && width_auto && !use_ratio_for_width) ||
         b.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_MAX_CONTENT)
            ? compute_intrinsic_sizes(tree, box_id, tree->options)
            : IntrinsicSizes{};

    float content_w = 0.0F;
    if (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT) {
        const float target_b = std::max(0.0F, intr.min_content_width - h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, target_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_MAX_CONTENT) {
        const float target_b = std::max(0.0F, intr.max_content_width - h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, target_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (!width_auto) {
        float specified = resolve_box_prop_px(tree, box_id, "width", b.style.width,
                                              container_content_width, container_content_width);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            specified = std::max(0.0F, specified - h_chrome);
        }
        content_w = clamp_dimension_box(tree, box_id, true, specified, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (use_ratio_for_width) {
        const float ref_h = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                ? (definite_content_height + v_chrome)
                                : definite_content_height;
        float ratio_w = ref_h * intr_ratio;
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            ratio_w = std::max(0.0F, ratio_w - h_chrome);
        }
        content_w = clamp_dimension_box(tree, box_id, true, ratio_w, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (!has_definite_width) {
        const float shrink_b = std::max(0.0F, std::max(intr.max_content_width, intr.min_content_width) - h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, shrink_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else {
        const float auto_avail =
            std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right);
        content_w = clamp_dimension_box(tree, box_id, true, auto_avail, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    }

    const bool ml_auto = (b.style.margin.left.unit == GRAVITY_LEN_AUTO);
    const bool mr_auto = (b.style.margin.right.unit == GRAVITY_LEN_AUTO);
    if (!width_auto) {
        const float free_space =
            container_content_width - (content_w + h_chrome + b.margin.left + b.margin.right);
        if (ml_auto && mr_auto) {
            const float half = std::max(0.0F, free_space * kHalf);
            b.margin.left = half;
            b.margin.right = half;
        } else if (ml_auto) {
            b.margin.left = std::max(0.0F, free_space);
        } else if (mr_auto) {
            b.margin.right = std::max(0.0F, free_space);
        }
    }
    b.content_box.width = content_w;
}

float collapse_margin_pair(float m1, float m2) noexcept {
    const float pos = std::max({0.0F, m1, m2});
    const float neg = std::min({0.0F, m1, m2});
    return pos + neg;
}

float solve_oof_axis(float cb_origin,
                     float cb_span,
                     GravityCssLength start_l,
                     GravityCssLength end_l,
                     GravityCssLength size_l,
                     GravityCssLength margin_s_l,
                     GravityCssLength margin_e_l,
                     bool is_border_box,
                     float padding_sum,
                     float border_sum,
                     float intr_min,
                     float intr_max,
                     float static_pos,
                     float& out_margin_start,
                     float& out_margin_end,
                     float& out_content_span) noexcept {
    const bool has_start = (start_l.unit != GRAVITY_LEN_AUTO && start_l.unit != GRAVITY_LEN_NONE);
    const bool has_end = (end_l.unit != GRAVITY_LEN_AUTO && end_l.unit != GRAVITY_LEN_NONE);
    const bool size_auto = (size_l.unit == GRAVITY_LEN_AUTO || size_l.unit == GRAVITY_LEN_NONE);
    const bool ms_auto = (margin_s_l.unit == GRAVITY_LEN_AUTO);
    const bool me_auto = (margin_e_l.unit == GRAVITY_LEN_AUTO);

    out_margin_start = ms_auto ? 0.0F : resolve_length_px(margin_s_l, cb_span, 0.0F);
    out_margin_end = me_auto ? 0.0F : resolve_length_px(margin_e_l, cb_span, 0.0F);
    const float chrome = padding_sum + border_sum;
    const float s_off = has_start ? resolve_length_px(start_l, cb_span, 0.0F) : 0.0F;
    const float e_off = has_end ? resolve_length_px(end_l, cb_span, 0.0F) : 0.0F;

    if (!size_auto) {
        float spec = resolve_length_px(size_l, cb_span, 0.0F);
        if (is_border_box) spec = std::max(0.0F, spec - chrome);
        out_content_span = spec;
    } else if (has_start && has_end) {
        out_content_span = std::max(0.0F, cb_span - s_off - e_off - chrome - out_margin_start - out_margin_end);
    } else {
        const float shrink = std::clamp(intr_max, intr_min, std::max(intr_min, cb_span));
        out_content_span = std::max(0.0F, shrink - chrome);
    }

    const float border_span = out_content_span + chrome;
    if (has_start && has_end && !size_auto) {
        const float free_m = cb_span - s_off - e_off - border_span -
                             (ms_auto ? 0.0F : out_margin_start) -
                             (me_auto ? 0.0F : out_margin_end);
        if (ms_auto && me_auto) {
            const float half = (free_m >= 0.0F) ? (free_m * kHalf) : 0.0F;
            out_margin_start = half;
            out_margin_end = half;
        } else if (ms_auto) {
            out_margin_start = std::max(0.0F, free_m);
        } else if (me_auto) {
            out_margin_end = std::max(0.0F, free_m);
        }
        return cb_origin + s_off + out_margin_start;
    }
    if (has_start) {
        return cb_origin + s_off + out_margin_start;
    }
    if (has_end) {
        return cb_origin + cb_span - e_off - border_span - out_margin_end;
    }
    return static_pos + out_margin_start;
}

void find_containing_block(const GravityLayoutTree* tree,
                           GravityBoxId child,
                           const GravityLayoutOptions& opts,
                           GravityRect& out_cb) noexcept {
    const BoxRecord& cb_child = tree->boxes[child];
    const bool is_fixed = (cb_child.style.position == GRAVITY_POSITION_FIXED);
    for (GravityBoxId p = cb_child.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
        const BoxRecord& pb = tree->boxes[p];
        const bool is_transform_cb = pb.style.transform.has_transform;
        const bool is_pos_cb = !is_fixed && (pb.style.position != GRAVITY_POSITION_STATIC);
        if (is_transform_cb || is_pos_cb) {
            out_cb = GravityRect{
                pb.content_box.x - pb.padding.left,
                pb.content_box.y - pb.padding.top,
                pb.content_box.width + pb.padding.left + pb.padding.right,
                pb.content_box.height + pb.padding.top + pb.padding.bottom};
            return;
        }
    }
    out_cb = GravityRect{0.0F, 0.0F, opts.viewport_width_px, opts.viewport_height_px};
}

} /* namespace */

void layout_inline_run_boxes(GravityLayoutTree* tree,
                             const GravityStyleTree* styles,
                             const std::vector<GravityBoxId>& inline_boxes,
                             const FloatTracker& floats,
                             float content_x,
                             float& cur_y,
                             float content_width,
                             GravityCssTextAlign text_align,
                             GravityCssDirection base_dir,
                             const GravityLayoutOptions& opts,
                             size_t depth,
                             GravityBoxId container_box) {
    if (inline_boxes.empty()) return;

    const bool cont_nowrap =
        (container_box != GRAVITY_BOX_INVALID &&
         tree->boxes[container_box].style.white_space == GRAVITY_WHITE_SPACE_NOWRAP);
    const GravityComputedStyleExt* cont_ext =
        (container_box != GRAVITY_BOX_INVALID) ? box_ext(tree, container_box) : nullptr;
    const bool ellipsis_active =
        (container_box != GRAVITY_BOX_INVALID && cont_ext != nullptr &&
         cont_ext->text_overflow == GRAVITY_TEXT_OVERFLOW_ELLIPSIS &&
         (cont_ext->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
          tree->boxes[container_box].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE));

    std::vector<LinePiece> pieces;
    for (const GravityBoxId b : inline_boxes) {
        tokenize_inline_pieces(tree, styles, b, content_width, opts, depth, nullptr, pieces);
    }
    if (pieces.empty()) return;

    struct PlacedPiece {
        LinePiece p;
        float rel_x = 0.0F;
    };
    struct Line {
        float y = 0.0F;
        float x_start = 0.0F;
        float avail_w = 0.0F;
        float used_w = 0.0F;
        float height = 0.0F;
        bool hard_break = false;
        std::vector<PlacedPiece> items;
    };

    std::vector<Line> lines;
    Line cur_line;
    cur_line.y = cur_y;
    floats.available_band(cur_line.y, 1.0F, content_x, content_width, cur_line.x_start,
                          cur_line.avail_w);

    auto commit_line = [&](bool hard_break) {
        if (cur_line.items.empty()) return;
        cur_line.hard_break = hard_break;
        /* UAX #9 Level reversal (L2) across contiguous odd/even embedding levels */
        const bool line_rtl = (base_dir == GRAVITY_DIRECTION_RTL);
        if (line_rtl) {
            for (size_t si = 1U; si + 1U < cur_line.items.size(); ++si) {
                if (cur_line.items[si].p.is_space &&
                    (cur_line.items[si - 1U].p.bidi_level % 2U) == 0U &&
                    (cur_line.items[si + 1U].p.bidi_level % 2U) == 0U &&
                    cur_line.items[si - 1U].p.box == cur_line.items[si + 1U].p.box) {
                    cur_line.items[si].p.bidi_level = 2U;
                }
            }
            std::reverse(cur_line.items.begin(), cur_line.items.end());
            /* Restore embedded LTR runs (level even > 0) back into LTR reading order */
            size_t i = 0U;
            while (i < cur_line.items.size()) {
                if ((cur_line.items[i].p.bidi_level % 2U) != 0U) { ++i; continue; }
                size_t j = i + 1U;
                while (j < cur_line.items.size() && (cur_line.items[j].p.bidi_level % 2U) == 0U) ++j;
                if (j - i > 1U) {
                    std::reverse(cur_line.items.begin() + static_cast<std::ptrdiff_t>(i),
                                 cur_line.items.begin() + static_cast<std::ptrdiff_t>(j));
                }
                i = j;
            }
        } else {
            size_t ri = 0U;
            while (ri < cur_line.items.size()) {
                if (!cur_line.items[ri].p.is_rtl) { ++ri; continue; }
                size_t rj = ri + 1U;
                while (rj < cur_line.items.size() && cur_line.items[rj].p.is_rtl) ++rj;
                if (rj - ri > 1U) {
                    std::reverse(cur_line.items.begin() + static_cast<std::ptrdiff_t>(ri),
                                 cur_line.items.begin() + static_cast<std::ptrdiff_t>(rj));
                }
                ri = rj;
            }
        }
        lines.push_back(cur_line);
        cur_y = cur_line.y + cur_line.height;
        cur_line = Line{};
        cur_line.y = cur_y;
        floats.available_band(cur_line.y, 1.0F, content_x, content_width, cur_line.x_start,
                              cur_line.avail_w);
    };

    for (const LinePiece& lp : pieces) {
        if (lp.is_oof_marker) {
            cur_line.items.push_back(PlacedPiece{lp, cur_line.used_w});
            continue;
        }
        if (lp.fragment == "\n") {
            cur_line.height = std::max(cur_line.height, lp.height);
            commit_line(true);
            continue;
        }
        if (lp.is_space && cur_line.items.empty()) {
            continue;
        }
        if (!cont_nowrap && !cur_line.items.empty() &&
            cur_line.used_w + lp.width > cur_line.avail_w + kFlowEps && !lp.is_space) {
            /* Trim trailing space on wrapped line before flushing */
            if (!cur_line.items.empty() && cur_line.items.back().p.is_space) {
                cur_line.used_w -= cur_line.items.back().p.width;
                cur_line.items.pop_back();
            }
            commit_line(false);
            if (lp.is_space) continue;
        }
        PlacedPiece pp{lp, cur_line.used_w};
        cur_line.used_w += lp.width;
        cur_line.height = std::max(cur_line.height, lp.height);
        cur_line.items.push_back(pp);
    }
    commit_line(true);

    /* Horizontal placement with justify / align + CSS UI 3 text-overflow: ellipsis clipping */
    if (ellipsis_active) {
        const uint32_t ecp = static_cast<uint32_t>(GRAVITY_LAYOUT_ELLIPSIS_CODEPOINT);
        std::string ell_utf8;
        ell_utf8.push_back(static_cast<char>(0xE0U | ((ecp >> 12U) & 0x0FU)));
        ell_utf8.push_back(static_cast<char>(0x80U | ((ecp >> 6U) & 0x3FU)));
        ell_utf8.push_back(static_cast<char>(0x80U | (ecp & 0x3FU)));

        for (Line& ln : lines) {
            if (ln.used_w <= ln.avail_w + kFlowEps || ln.items.empty()) continue;
            const BoxRecord& cb = tree->boxes[container_box];
            const float ell_w =
                measure_text(opts, ell_utf8, cb.style.font_size_px, cb.style.font_weight,
                             cont_ext->letter_spacing_px, cont_ext->word_spacing_px)
                    .width_px;
            const float budget = std::max(0.0F, ln.avail_w - ell_w);
            float acc_w = 0.0F;
            size_t cut_idx = ln.items.size();
            for (size_t k = 0U; k < ln.items.size(); ++k) {
                PlacedPiece& it = ln.items[k];
                if (it.p.is_oof_marker) continue;
                if (acc_w + it.p.width <= budget + kFlowEps) {
                    acc_w += it.p.width;
                    continue;
                }
                if (!it.p.is_atomic && !it.p.fragment.empty()) {
                    const BoxRecord& tb = tree->boxes[it.p.box];
                    const GravityComputedStyleExt* tex = box_ext(tree, it.p.box);
                    const float ls = tex != nullptr ? tex->letter_spacing_px : 0.0F;
                    const float ws = tex != nullptr ? tex->word_spacing_px : 0.0F;
                    size_t best_byte = 0U;
                    size_t pos = 0U;
                    while (pos < it.p.fragment.size()) {
                        uint32_t cp = 0U;
                        const size_t step = utf8_decode_one(it.p.fragment, pos, cp);
                        const float pre_w =
                            measure_text(opts, std::string_view(it.p.fragment.data(), pos + step),
                                         tb.style.font_size_px, tb.style.font_weight, ls, ws)
                                .width_px;
                        if (acc_w + pre_w > budget + kFlowEps) break;
                        pos += step;
                        best_byte = pos;
                    }
                    it.p.fragment.resize(best_byte);
                    it.p.fragment += ell_utf8;
                    it.p.width = measure_text(opts, it.p.fragment, tb.style.font_size_px,
                                              tb.style.font_weight, ls, ws)
                                     .width_px;
                    if (tb.kind == GRAVITY_BOX_TEXT) {
                        tree->boxes[it.p.box].text = it.p.fragment;
                    }
                    acc_w += it.p.width;
                    cut_idx = k + 1U;
                } else {
                    cut_idx = k;
                }
                break;
            }
            if (cut_idx < ln.items.size()) ln.items.resize(cut_idx);
            ln.used_w = acc_w;
        }
    }

    for (size_t li = 0U; li < lines.size(); ++li) {
        Line& ln = lines[li];
        const float free_w = std::max(0.0F, ln.avail_w - ln.used_w);
        const bool do_justify =
            (text_align == GRAVITY_TEXT_ALIGN_JUSTIFY) && !ln.hard_break && (li + 1U < lines.size());
        float extra_per_space = 0.0F;
        if (do_justify && free_w > 0.0F) {
            size_t sp_cnt = 0U;
            for (const PlacedPiece& pp : ln.items) {
                if (pp.p.is_space) ++sp_cnt;
            }
            if (sp_cnt > 0U) extra_per_space = free_w / static_cast<float>(sp_cnt);
        }

        const bool line_rtl = (base_dir == GRAVITY_DIRECTION_RTL);
        float offset = 0.0F;
        if (!do_justify) {
            if (text_align == GRAVITY_TEXT_ALIGN_CENTER) offset = free_w * kHalf;
            else if (text_align == GRAVITY_TEXT_ALIGN_RIGHT ||
                     (line_rtl && text_align == GRAVITY_TEXT_ALIGN_LEFT)) {
                offset = free_w;
            }
        }

        float x_cursor = ln.x_start + offset;
        for (PlacedPiece& it : ln.items) {
            it.rel_x = x_cursor;
            if (it.p.is_oof_marker) {
                BoxRecord& ob = tree->boxes[it.p.box];
                ob.static_pos_x = x_cursor;
                ob.static_pos_y = ln.y;
                ob.has_static_pos = true;
                continue;
            }
            x_cursor += it.p.width + (it.p.is_space ? extra_per_space : 0.0F);
        }
    }

    /* Commit bounding rects onto inline/text/atomic boxes */
    std::vector<bool> initialized(tree->boxes.size(), false);
    for (const Line& ln : lines) {
        for (const PlacedPiece& pp : ln.items) {
            if (pp.p.is_oof_marker) continue;
            BoxRecord& b = tree->boxes[pp.p.box];
            if (pp.p.is_atomic) {
                const float target_bx = pp.rel_x + b.margin.left;
                const float target_by = ln.y + (ln.height - b.border_box.height) + b.margin.top;
                shift_box_subtree(tree, pp.p.box, target_bx - b.border_box.x, target_by - b.border_box.y);
            } else {
                const float px0 = pp.rel_x;
                const float py0 = ln.y;
                const float px1 = pp.rel_x + pp.p.width;
                const float py1 = ln.y + pp.p.height;
                if (!initialized[pp.p.box]) {
                    b.content_box = GravityRect{px0, py0, pp.p.width, pp.p.height};
                    initialized[pp.p.box] = true;
                } else {
                    const float x0 = std::min(b.content_box.x, px0);
                    const float y0 = std::min(b.content_box.y, py0);
                    const float x1 = std::max(b.content_box.x + b.content_box.width, px1);
                    const float y1 = std::max(b.content_box.y + b.content_box.height, py1);
                    b.content_box = GravityRect{x0, y0, x1 - x0, y1 - y0};
                }
                update_border_box_from_content(b);
            }
        }
    }

    /* Bounding boxes for inline elements (recursive post-order for nested spans!) */
    std::vector<GravityBoxId> inline_nodes;
    for (const GravityBoxId ib : inline_boxes) {
        if (tree->boxes[ib].kind == GRAVITY_BOX_INLINE) {
            std::vector<GravityBoxId> sub{ib};
            for (size_t idx = 0U; idx < sub.size(); ++idx) {
                for (GravityBoxId ch = tree->boxes[sub[idx]].first_child;
                     ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    if (tree->boxes[ch].kind == GRAVITY_BOX_INLINE && !is_out_of_flow(tree->boxes[ch])) {
                        sub.push_back(ch);
                    }
                }
            }
            for (auto rit = sub.rbegin(); rit != sub.rend(); ++rit) inline_nodes.push_back(*rit);
        }
    }
    for (const GravityBoxId ib : inline_nodes) {
        BoxRecord& b = tree->boxes[ib];
        bool first = true;
        float fallback_x = content_x;
        float fallback_y = lines.empty() ? cur_y : lines.front().y;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) {
                if (cb.has_static_pos) {
                    fallback_x = cb.static_pos_x;
                    fallback_y = cb.static_pos_y;
                }
                continue;
            }
            const GravityRect& r = cb.border_box;
            if (first) {
                b.content_box = r;
                first = false;
            } else {
                const float x0 = std::min(b.content_box.x, r.x);
                const float y0 = std::min(b.content_box.y, r.y);
                const float x1 = std::max(b.content_box.x + b.content_box.width, r.x + r.width);
                const float y1 = std::max(b.content_box.y + b.content_box.height, r.y + r.height);
                b.content_box = GravityRect{x0, y0, x1 - x0, y1 - y0};
            }
        }
        if (first) {
            b.content_box = GravityRect{fallback_x, fallback_y, 0.0F, 0.0F};
        }
        update_border_box_from_content(b);
    }
}

void position_all_out_of_flow(GravityLayoutTree* tree,
                              const GravityStyleTree* styles,
                              const GravityLayoutOptions& opts,
                              size_t depth) {
    /* Index loop allows arbitrarily nested abspos children discovered during OOF layout! */
    for (size_t i = 0U; i < tree->deferred_oof_boxes.size(); ++i) {
        const GravityBoxId child = tree->deferred_oof_boxes[i];
        GravityRect cb{};
        find_containing_block(tree, child, opts, cb);

        BoxRecord& b = tree->boxes[child];
        b.padding = resolve_edges_px(b.style.padding, cb.width);
        b.border = resolve_edges_px(b.style.border_width, cb.width);

        const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
        const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, child, opts);

        float ml = 0.0F, mr = 0.0F, cw = 0.0F;
        const bool is_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        const float nx = solve_oof_axis(
            cb.x, cb.width, b.style.inset.left, b.style.inset.right, b.style.width,
            b.style.margin.left, b.style.margin.right, is_bb, b.padding.left + b.padding.right,
            b.border.left + b.border.right, intr.min_content_width, intr.max_content_width,
            b.has_static_pos ? b.static_pos_x : cb.x, ml, mr, cw);
        b.margin.left = ml;
        b.margin.right = mr;
        cw = clamp_dimension_box(tree, child, true, cw, b.style.min_width, b.style.max_width, cb.width, &intr);

        /* Pre-measure height cleanly by laying out subtree at resolved cw */
        const GravityCssLength saved_w = b.style.width;
        const GravityCssLength saved_h = b.style.height;
        b.style.width = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (cw + h_chrome) : cw, 0.0F};
        b.content_box = GravityRect{nx + b.padding.left + b.border.left, cb.y, cw, 0.0F};

        FloatTracker oof_floats;
        layout_box_node(tree, styles, child, cw, cb.height, true, opts, depth + 1U, &oof_floats, 0.0F, nullptr);
        BoxRecord& after_measure = tree->boxes[child];
        const float intr_h = after_measure.content_box.height + v_chrome;

        float mt = 0.0F, mb = 0.0F, ch = 0.0F;
        const float ny = solve_oof_axis(
            cb.y, cb.height, b.style.inset.top, b.style.inset.bottom, after_measure.style.height,
            after_measure.style.margin.top, after_measure.style.margin.bottom, is_bb,
            after_measure.padding.top + after_measure.padding.bottom,
            after_measure.border.top + after_measure.border.bottom, intr_h, intr_h,
            after_measure.has_static_pos ? after_measure.static_pos_y : cb.y, mt, mb, ch);
        after_measure.margin.top = mt;
        after_measure.margin.bottom = mb;
        ch = clamp_dimension_box(tree, child, false, ch, after_measure.style.min_height,
                                 after_measure.style.max_height, cb.height, nullptr);

        if (std::fabs(ch - after_measure.content_box.height) > 0.1F) {
            after_measure.content_box.height = ch;
            update_border_box_from_content(after_measure);
        }
        after_measure.style.width = saved_w;
        after_measure.style.height = saved_h;

        shift_box_subtree(tree, child, nx - after_measure.border_box.x, ny - after_measure.border_box.y);
    }
}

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
                           CollapsedBlockOutcome* out_outcome) {
    FloatTracker local_floats;
    FloatTracker* active_floats = bfc_floats != nullptr ? bfc_floats : &local_floats;
    const BoxRecord& cont_box = tree->boxes[container];
    const bool cont_bfc = establishes_bfc(tree, cont_box);
    const bool allow_top_parent_collapse =
        !cont_bfc && cont_box.padding.top == 0.0F && cont_box.border.top == 0.0F;
    const bool allow_bottom_parent_collapse =
        !cont_bfc && cont_box.padding.bottom == 0.0F && cont_box.border.bottom == 0.0F &&
        !has_definite_height;

    float cur_y = content_y;
    float pending_margin_bottom = 0.0F;
    bool has_previous_block = false;
    bool saw_inline = false;
    float first_child_top_margin = 0.0F;
    bool collapsed_with_first = false;
    float max_child_right = content_x + content_width;

    std::vector<GravityBoxId> pending_inline;

    auto flush_inline = [&]() {
        if (pending_inline.empty()) return;
        saw_inline = true;
        cur_y += pending_margin_bottom;
        pending_margin_bottom = 0.0F;
        has_previous_block = false;
        layout_inline_run_boxes(tree, styles, pending_inline, *active_floats, content_x, cur_y,
                                content_width, tree->boxes[container].style.text_align,
                                tree->boxes[container].style.direction, opts, depth, container);
        for (const GravityBoxId ib : pending_inline) {
            const BoxRecord& r = tree->boxes[ib];
            max_child_right = std::max(max_child_right, r.border_box.x + r.border_box.width);
        }
        pending_inline.clear();
    };

    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb)) {
            flush_inline();
            tree->boxes[ch].static_pos_x = content_x;
            tree->boxes[ch].static_pos_y = cur_y + pending_margin_bottom;
            tree->boxes[ch].has_static_pos = true;
            tree->deferred_oof_boxes.push_back(ch);
            continue;
        }
        if (cb.style.float_mode != GRAVITY_FLOAT_NONE) {
            flush_inline();
            FloatTracker float_inner;
            layout_box_node(tree, styles, ch, content_width, content_height,
                            cb.style.width.unit != GRAVITY_LEN_AUTO, opts, depth + 1U,
                            &float_inner, 0.0F, nullptr);
            BoxRecord& fb = tree->boxes[ch];
            const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
            const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
            float fy = std::max(cur_y, active_floats->lowest_y_for_clear(fb.style.clear_mode, cur_y));
            float avail_x = content_x;
            float avail_w = content_width;
            active_floats->available_band(fy, fh, content_x, content_width, avail_x, avail_w);
            while (fw > avail_w && avail_w < content_width) {
                fy += 1.0F;
                active_floats->available_band(fy, fh, content_x, content_width, avail_x, avail_w);
            }
            const float fx = (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                                 ? avail_x
                                 : (avail_x + avail_w - fw);
            shift_box_subtree(tree, ch, (fx + fb.margin.left) - fb.border_box.x,
                              (fy + fb.margin.top) - fb.border_box.y);
            active_floats->floats.push_back(FloatRect{fx, fy, fw, fh, fb.style.float_mode});
            continue;
        }

        const bool is_block =
            !is_inline_display(cb.style.display) && cb.kind != GRAVITY_BOX_TEXT;
        if (!is_block) {
            pending_inline.push_back(ch);
            continue;
        }

        flush_inline();

        if (cb.style.clear_mode != GRAVITY_CLEAR_NONE) {
            const float clr_y = active_floats->lowest_y_for_clear(cb.style.clear_mode, cur_y);
            if (clr_y > cur_y) {
                cur_y = clr_y;
                pending_margin_bottom = 0.0F;
            }
        }

        const bool is_first_flow = !has_previous_block && !saw_inline;
        tree->boxes[ch].content_box.x = content_x;
        tree->boxes[ch].content_box.y = cur_y;
        CollapsedBlockOutcome child_out{};
        layout_box_node(tree, styles, ch, content_width, content_height, true, opts, depth + 1U,
                        active_floats, 0.0F, &child_out);

        BoxRecord& updated = tree->boxes[ch];
        const float mt = child_out.collapsed_top_with_first_child
                             ? collapse_margin_pair(updated.margin.top, child_out.top_collapsed_margin)
                             : updated.margin.top;
        const float mb = child_out.collapsed_bottom_with_last_child
                             ? collapse_margin_pair(updated.margin.bottom, child_out.bottom_collapsed_margin)
                             : updated.margin.bottom;

        if (child_out.is_self_collapsing) {
            const float m_self = collapse_margin_pair(mt, mb);
            const float hyp_y =
                cur_y + (has_previous_block ? collapse_margin_pair(pending_margin_bottom, m_self) : m_self);
            const float final_border_x = content_x + updated.margin.left;
            shift_box_subtree(tree, ch, final_border_x - updated.border_box.x,
                              hyp_y - updated.border_box.y);
            if (is_first_flow && allow_top_parent_collapse) {
                first_child_top_margin =
                    collapsed_with_first ? collapse_margin_pair(first_child_top_margin, m_self) : m_self;
                collapsed_with_first = true;
            } else if (has_previous_block) {
                pending_margin_bottom = collapse_margin_pair(pending_margin_bottom, m_self);
            } else {
                pending_margin_bottom = m_self;
                has_previous_block = true;
            }
            continue;
        }

        float step_y = mt;
        if (is_first_flow && allow_top_parent_collapse) {
            first_child_top_margin =
                collapsed_with_first ? collapse_margin_pair(first_child_top_margin, mt) : mt;
            collapsed_with_first = true;
            step_y = 0.0F; /* Parent will absorb combined margin! */
        } else if (has_previous_block) {
            step_y = collapse_margin_pair(pending_margin_bottom, mt);
        }

        const float final_border_y = cur_y + step_y;
        float block_avail_x = content_x;
        if (establishes_bfc(tree, updated) && updated.style.width.unit == GRAVITY_LEN_AUTO) {
            float bw = content_width;
            active_floats->available_band(final_border_y, std::max(1.0F, updated.border_box.height),
                                          content_x, content_width, block_avail_x, bw);
        }
        const float final_border_x = block_avail_x + updated.margin.left;
        shift_box_subtree(tree, ch, final_border_x - updated.border_box.x,
                          final_border_y - updated.border_box.y);

        max_child_right = std::max(max_child_right, updated.border_box.x + updated.border_box.width);
        cur_y = final_border_y + updated.border_box.height;
        pending_margin_bottom = mb;
        has_previous_block = true;
    }

    flush_inline();
    float bottom_margin_absorbed = 0.0F;
    if (allow_bottom_parent_collapse && has_previous_block) {
        bottom_margin_absorbed = pending_margin_bottom;
    } else {
        cur_y += pending_margin_bottom;
    }

    float raw_used = std::max(0.0F, cur_y - content_y);
    if (cont_bfc) {
        raw_used = std::max(raw_used, active_floats->max_bottom() - content_y);
    }
    out_used_height = raw_used;
    tree->boxes[container].scroll_width = std::max(content_width, max_child_right - content_x);
    tree->boxes[container].scroll_height = raw_used;

    if (out_outcome != nullptr) {
        out_outcome->used_height = raw_used;
        out_outcome->collapsed_top_with_first_child = collapsed_with_first;
        out_outcome->top_collapsed_margin = first_child_top_margin;
        out_outcome->collapsed_bottom_with_last_child = allow_bottom_parent_collapse && has_previous_block;
        out_outcome->bottom_collapsed_margin = bottom_margin_absorbed;
        out_outcome->is_self_collapsing =
            allow_top_parent_collapse && allow_bottom_parent_collapse && !saw_inline &&
            raw_used <= 0.0F;
    }

    /* CSS Positioned Layout Level 3: position: sticky clamping against scrollport & container */
    float scroll_x = opts.scroll_x_px;
    float scroll_y = opts.scroll_y_px;
    if (opts.scroll_offsets != nullptr && opts.scroll_offset_count > 0U) {
        const GravityNodeId cnode = tree->boxes[container].dom_node;
        for (size_t si = 0U; si < opts.scroll_offset_count; ++si) {
            if (opts.scroll_offsets[si].scroll_container == cnode) {
                scroll_x = opts.scroll_offsets[si].scroll_x_px;
                scroll_y = opts.scroll_offsets[si].scroll_y_px;
                break;
            }
        }
    }
    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& sb = tree->boxes[ch];
        if (sb.style.position != GRAVITY_POSITION_STICKY) continue;
        float dx = 0.0F;
        float dy = 0.0F;
        if (sb.style.inset.top.unit != GRAVITY_LEN_AUTO) {
            const float top_off = resolve_length_px(sb.style.inset.top, content_height, 0.0F);
            const float static_y = sb.border_box.y;
            const float container_span_h = std::max(out_used_height, content_height);
            const float max_y = std::max(
                static_y, content_y + container_span_h - sb.border_box.height - sb.margin.bottom);
            const float target_y = std::clamp(std::max(static_y, scroll_y + top_off), static_y, max_y);
            dy = target_y - static_y;
        }
        if (sb.style.inset.left.unit != GRAVITY_LEN_AUTO) {
            const float left_off = resolve_length_px(sb.style.inset.left, content_width, 0.0F);
            const float static_x = sb.border_box.x;
            const float max_x = std::max(
                static_x, content_x + content_width - sb.border_box.width - sb.margin.right);
            const float target_x = std::clamp(std::max(static_x, scroll_x + left_off), static_x, max_x);
            dx = target_x - static_x;
        }
        shift_box_subtree(tree, ch, dx, dy);
    }
}

void layout_box_node(GravityLayoutTree* tree,
                     const GravityStyleTree* styles,
                     GravityBoxId box,
                     float container_content_width,
                     float container_content_height,
                     bool has_definite_width,
                     const GravityLayoutOptions& opts,
                     size_t depth,
                     FloatTracker* inherited_bfc_floats,
                     float parent_collapsed_top_margin,
                     CollapsedBlockOutcome* out_outcome) {
    (void)parent_collapsed_top_margin;
    if (box == GRAVITY_BOX_INVALID || depth > opts.max_layout_depth) return;
    BoxRecord& b = tree->boxes[box];

    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityComputedStyleExt* ex = box_ext(tree, box);
        const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
        const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
        const GravityTextMetrics tm =
            measure_text(opts, b.text, b.style.font_size_px, b.style.font_weight, ls, ws);
        b.content_box.width = tm.width_px;
        b.content_box.height = b.style.line_height_px;
        update_border_box_from_content(b);
        return;
    }

    const GravityComputedStyleExt* ex = box_ext(tree, box);
    const GravityEdgeSizes v_pad = resolve_edges_px(b.style.padding, container_content_width);
    const GravityEdgeSizes v_brd = resolve_edges_px(b.style.border_width, container_content_width);
    const float v_chrome = v_pad.top + v_pad.bottom + v_brd.top + v_brd.bottom;
    const bool has_def_h =
        (b.style.height.unit == GRAVITY_LEN_PX ||
         (b.style.height.unit == GRAVITY_LEN_PERCENT && container_content_height > 0.0F) ||
         (b.style.height.unit == GRAVITY_LEN_CALC && container_content_height > 0.0F));
    float spec_ch = 0.0F;
    if (has_def_h) {
        spec_ch = resolve_box_prop_px(tree, box, "height", b.style.height, container_content_height, 0.0F);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            spec_ch = std::max(0.0F, spec_ch - v_chrome);
        }
    }

    resolve_horizontal_block_constraints(tree, box, container_content_width, has_definite_width,
                                         has_def_h ? spec_ch : -1.0F);
    const float cw = b.content_box.width;

    const float eff_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((b.has_intrinsic_hint && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                   ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                   : 0.0F);
    if (!has_def_h && eff_ratio > 0.0F) {
        spec_ch = cw / eff_ratio;
    }

    b.content_box.x += b.padding.left + b.border.left;
    b.content_box.y += b.padding.top + b.border.top;
    const float cx = b.content_box.x;
    const float cy = b.content_box.y;

    FloatTracker own_bfc_floats;
    FloatTracker* float_ctx =
        establishes_bfc(tree, b) ? &own_bfc_floats
                                 : (inherited_bfc_floats != nullptr ? inherited_bfc_floats : &own_bfc_floats);

    float used_h = 0.0F;
    if (b.kind == GRAVITY_BOX_FLEX) {
        layout_flex_container(tree, styles, box, cw, spec_ch, has_def_h, opts, depth, used_h);
    } else if (b.kind == GRAVITY_BOX_GRID) {
        layout_grid_container(tree, styles, box, cw, spec_ch, has_def_h, opts, depth, used_h);
    } else if (b.kind == GRAVITY_BOX_TABLE) {
        const bool table_def_w =
            (b.style.width.unit != GRAVITY_LEN_AUTO && b.style.width.unit != GRAVITY_LEN_NONE);
        layout_table_container(tree, styles, box, cw, spec_ch, table_def_w, opts, depth, used_h);
    } else {
        layout_block_children(tree, styles, box, cx, cy, cw, spec_ch, has_def_h, opts, depth,
                              float_ctx, used_h, out_outcome);
    }

    float raw_h = has_def_h ? spec_ch : used_h;
    const float box_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((tree->boxes[box].has_intrinsic_hint && tree->boxes[box].intrinsic_hint_w > 0.0F &&
                tree->boxes[box].intrinsic_hint_h > 0.0F)
                   ? (tree->boxes[box].intrinsic_hint_w / tree->boxes[box].intrinsic_hint_h)
                   : 0.0F);
    if (!has_def_h && box_ratio > 0.0F) {
        raw_h = std::max(raw_h, cw / box_ratio);
    }
    tree->boxes[box].content_box.height =
        clamp_dimension_box(tree, box, false, raw_h, tree->boxes[box].style.min_height,
                            tree->boxes[box].style.max_height, container_content_height, nullptr);

    /* Apply position: relative visual offset after sizing children */
    BoxRecord& finalized = tree->boxes[box];
    if (finalized.style.position == GRAVITY_POSITION_RELATIVE) {
        float dx = 0.0F;
        float dy = 0.0F;
        if (finalized.style.inset.left.unit != GRAVITY_LEN_AUTO) {
            dx = resolve_box_prop_px(tree, box, "left", finalized.style.inset.left,
                                     container_content_width, 0.0F);
        } else if (finalized.style.inset.right.unit != GRAVITY_LEN_AUTO) {
            dx = -resolve_box_prop_px(tree, box, "right", finalized.style.inset.right,
                                      container_content_width, 0.0F);
        }
        if (finalized.style.inset.top.unit != GRAVITY_LEN_AUTO) {
            dy = resolve_box_prop_px(tree, box, "top", finalized.style.inset.top,
                                     container_content_height, 0.0F);
        } else if (finalized.style.inset.bottom.unit != GRAVITY_LEN_AUTO) {
            dy = -resolve_box_prop_px(tree, box, "bottom", finalized.style.inset.bottom,
                                      container_content_height, 0.0F);
        }
        shift_box_subtree(tree, box, dx, dy);
    }

    update_border_box_from_content(tree->boxes[box]);
}

} /* namespace gravity::layout_internal */
