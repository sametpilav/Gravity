#include "layout_internal.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr uint32_t kBidiHebrewStart = 0x0590U;
constexpr uint32_t kBidiMiscEnd = 0x08FFU;
constexpr uint32_t kBidiPresAStart = 0xFB50U;
constexpr uint32_t kBidiPresAEnd = 0xFDFFU;
constexpr uint32_t kBidiPresBStart = 0xFE70U;
constexpr uint32_t kBidiPresBEnd = 0xFEFFU;

bool is_strong_rtl_cp(uint32_t cp) noexcept {
    return (cp >= kBidiHebrewStart && cp <= kBidiMiscEnd) ||
           (cp >= kBidiPresAStart && cp <= kBidiPresAEnd) ||
           (cp >= kBidiPresBStart && cp <= kBidiPresBEnd);
}

bool contains_rtl_utf8(std::string_view s) noexcept {
    size_t i = 0U;
    while (i < s.size()) {
        const uint8_t b = static_cast<uint8_t>(s[i]);
        if (b < 0x80U) { ++i; continue; }
        uint32_t cp = 0U;
        size_t step = 1U;
        if ((b & 0xE0U) == 0xC0U && i + 1U < s.size()) {
            cp = ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i + 1U]) & 0x3FU);
            step = 2U;
        } else if ((b & 0xF0U) == 0xE0U && i + 2U < s.size()) {
            cp = ((b & 0x0FU) << 12U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 2U]) & 0x3FU);
            step = 3U;
        } else if ((b & 0xF8U) == 0xF0U && i + 3U < s.size()) {
            step = 4U;
        }
        if (is_strong_rtl_cp(cp)) return true;
        i += step;
    }
    return false;
}

struct LinePiece {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    std::string fragment;
    float width = 0.0F;
    float height = 0.0F;
    bool is_rtl = false;
};

struct FloatTracker {
    std::vector<FloatRect> floats;

    float lowest_y_for_clear(GravityCssClear clr) const noexcept {
        float y = 0.0F;
        for (const FloatRect& f : floats) {
            if (clr == GRAVITY_CLEAR_BOTH ||
                (clr == GRAVITY_CLEAR_LEFT && f.side == GRAVITY_FLOAT_LEFT) ||
                (clr == GRAVITY_CLEAR_RIGHT && f.side == GRAVITY_FLOAT_RIGHT)) {
                y = std::max(y, f.y + f.height);
            }
        }
        return y;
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

void tokenize_inline_pieces(const GravityLayoutTree* tree,
                            GravityBoxId box,
                            const GravityLayoutOptions& opts,
                            std::vector<LinePiece>& out_pieces) {
    const BoxRecord& b = tree->boxes[box];
    if (b.kind == GRAVITY_BOX_TEXT) {
        const std::string& txt = b.text;
        size_t i = 0U;
        while (i < txt.size()) {
            if (txt[i] == '\n') {
                out_pieces.push_back(LinePiece{box, "\n", 0.0F, b.style.line_height_px, false});
                ++i;
                continue;
            }
            const size_t s = i;
            if (txt[i] == ' ') {
                ++i;
            } else {
                while (i < txt.size() && txt[i] != ' ' && txt[i] != '\n') ++i;
            }
            const std::string_view frag(txt.data() + s, i - s);
            const bool rtl_piece =
                (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(frag);
            float w = 0.0F;
            if (opts.shaping_port.shape_run != nullptr) {
                opts.shaping_port.shape_run(
                    frag.data(), frag.size(), b.style.font_size_px, b.style.font_weight,
                    rtl_piece ? GRAVITY_DIRECTION_RTL : b.style.direction, &w,
                    opts.shaping_port.user_ctx);
            } else {
                w = measure_text(opts, frag, b.style.font_size_px, b.style.font_weight).width_px;
            }
            out_pieces.push_back(
                LinePiece{box, std::string(frag), w, b.style.line_height_px, rtl_piece});
        }
        return;
    }
    if (b.kind == GRAVITY_BOX_INLINE_BLOCK) {
        out_pieces.push_back(LinePiece{box, "", 0.0F, 0.0F, b.style.direction == GRAVITY_DIRECTION_RTL});
        return;
    }
    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        tokenize_inline_pieces(tree, ch, opts, out_pieces);
    }
}

void layout_inline_run(GravityLayoutTree* tree,
                       const GravityStyleTree* styles,
                       const std::vector<GravityBoxId>& inline_boxes,
                       const FloatTracker& floats,
                       float content_x,
                       float& cur_y,
                       float content_width,
                       GravityCssTextAlign text_align,
                       GravityCssDirection base_dir,
                       const GravityLayoutOptions& opts,
                       size_t depth) {
    if (inline_boxes.empty()) return;

    std::vector<LinePiece> pieces;
    for (const GravityBoxId b : inline_boxes) {
        const BoxRecord& br = tree->boxes[b];
        if (br.kind == GRAVITY_BOX_INLINE_BLOCK) {
            layout_box_node(tree, styles, b, content_width, 0.0F, true, opts, depth + 1U);
            const BoxRecord& after = tree->boxes[b];
            const float tot_w = after.border_box.width + after.margin.left + after.margin.right;
            const float tot_h = after.border_box.height + after.margin.top + after.margin.bottom;
            pieces.push_back(LinePiece{b, "", tot_w, tot_h, br.style.direction == GRAVITY_DIRECTION_RTL});
        } else {
            tokenize_inline_pieces(tree, b, opts, pieces);
        }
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
        std::vector<PlacedPiece> items;
    };

    std::vector<Line> lines;
    Line cur_line;
    cur_line.y = cur_y;
    floats.available_band(cur_line.y, 1.0F, content_x, content_width, cur_line.x_start,
                          cur_line.avail_w);

    auto flush_line = [&]() {
        if (cur_line.items.empty()) return;
        const bool line_rtl = (base_dir == GRAVITY_DIRECTION_RTL);
        if (line_rtl) {
            std::reverse(cur_line.items.begin(), cur_line.items.end());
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
        float free_w = std::max(0.0F, cur_line.avail_w - cur_line.used_w);
        float offset = 0.0F;
        if (text_align == GRAVITY_TEXT_ALIGN_CENTER) offset = free_w * kHalf;
        else if (text_align == GRAVITY_TEXT_ALIGN_RIGHT ||
                 (line_rtl && text_align == GRAVITY_TEXT_ALIGN_LEFT)) {
            offset = free_w;
        }
        float x_cursor = cur_line.x_start + offset;
        for (auto& it : cur_line.items) {
            it.rel_x = x_cursor;
            x_cursor += it.p.width;
        }
        lines.push_back(cur_line);
        cur_y = cur_line.y + cur_line.height;
        cur_line = Line{};
        cur_line.y = cur_y;
        floats.available_band(cur_line.y, 1.0F, content_x, content_width, cur_line.x_start,
                              cur_line.avail_w);
    };

    for (const LinePiece& lp : pieces) {
        if (lp.fragment == "\n") {
            cur_line.height = std::max(cur_line.height, lp.height);
            flush_line();
            continue;
        }
        if (lp.fragment == " " && cur_line.items.empty()) {
            continue; /* Trim leading space on wrapped line */
        }
        if (!cur_line.items.empty() && cur_line.used_w + lp.width > cur_line.avail_w + 0.01F) {
            flush_line();
            if (lp.fragment == " ") continue;
        }
        PlacedPiece pp{lp, cur_line.used_w};
        cur_line.used_w += lp.width;
        cur_line.height = std::max(cur_line.height, lp.height);
        cur_line.items.push_back(pp);
    }
    flush_line();

    /* Commit bounding rects back onto inline/text/inline-block boxes */
    std::vector<bool> initialized(tree->boxes.size(), false);
    for (const Line& ln : lines) {
        for (const PlacedPiece& pp : ln.items) {
            BoxRecord& b = tree->boxes[pp.p.box];
            if (b.kind == GRAVITY_BOX_INLINE_BLOCK) {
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
    for (const GravityBoxId ib : inline_boxes) {
        BoxRecord& b = tree->boxes[ib];
        if (b.kind == GRAVITY_BOX_INLINE) {
            bool first = true;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const GravityRect& r = tree->boxes[ch].border_box;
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
            update_border_box_from_content(b);
        }
    }
}

void resolve_horizontal_block_constraints(BoxRecord& b, float container_content_width) noexcept {
    b.padding = resolve_edges_px(b.style.padding, container_content_width);
    b.border = resolve_edges_px(b.style.border_width, container_content_width);
    b.margin = resolve_edges_px(b.style.margin, container_content_width);

    const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
    const bool width_auto = (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
    float content_w = 0.0F;
    if (!width_auto) {
        float specified = resolve_length_px(b.style.width, container_content_width, container_content_width);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            specified = std::max(0.0F, specified - h_chrome);
        }
        content_w = clamp_dimension(specified, b.style.min_width, b.style.max_width, container_content_width);
    } else {
        const float auto_avail =
            std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right);
        content_w = clamp_dimension(auto_avail, b.style.min_width, b.style.max_width, container_content_width);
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
    /* CSS 2.2 §8.3.1 signed margin collapse: max(positive) + min(negative) */
    const float pos = std::max({0.0F, m1, m2});
    const float neg = std::min({0.0F, m1, m2});
    return pos + neg;
}

void position_out_of_flow_child(GravityLayoutTree* tree,
                                const GravityStyleTree* styles,
                                GravityBoxId child,
                                const BoxRecord& container_box,
                                const GravityLayoutOptions& opts,
                                size_t depth) {
    BoxRecord& b = tree->boxes[child];
    const float cb_w = (b.style.position == GRAVITY_POSITION_FIXED)
                           ? opts.viewport_width_px
                           : (container_box.content_box.width + container_box.padding.left +
                              container_box.padding.right);
    const float cb_h = (b.style.position == GRAVITY_POSITION_FIXED)
                           ? opts.viewport_height_px
                           : (container_box.content_box.height + container_box.padding.top +
                              container_box.padding.bottom);
    const float cb_x = (b.style.position == GRAVITY_POSITION_FIXED)
                           ? 0.0F
                           : (container_box.content_box.x - container_box.padding.left);
    const float cb_y = (b.style.position == GRAVITY_POSITION_FIXED)
                           ? 0.0F
                           : (container_box.content_box.y - container_box.padding.top);

    layout_box_node(tree, styles, child, cb_w, cb_h, b.style.width.unit != GRAVITY_LEN_AUTO, opts, depth + 1U);
    BoxRecord& updated = tree->boxes[child];

    float nx = updated.border_box.x;
    float ny = updated.border_box.y;
    if (updated.style.inset.left.unit != GRAVITY_LEN_AUTO) {
        nx = cb_x + resolve_length_px(updated.style.inset.left, cb_w, 0.0F) + updated.margin.left;
    } else if (updated.style.inset.right.unit != GRAVITY_LEN_AUTO) {
        nx = cb_x + cb_w - resolve_length_px(updated.style.inset.right, cb_w, 0.0F) -
             updated.border_box.width - updated.margin.right;
    }
    if (updated.style.inset.top.unit != GRAVITY_LEN_AUTO) {
        ny = cb_y + resolve_length_px(updated.style.inset.top, cb_h, 0.0F) + updated.margin.top;
    } else if (updated.style.inset.bottom.unit != GRAVITY_LEN_AUTO) {
        ny = cb_y + cb_h - resolve_length_px(updated.style.inset.bottom, cb_h, 0.0F) -
             updated.border_box.height - updated.margin.bottom;
    }
    shift_box_subtree(tree, child, nx - updated.border_box.x, ny - updated.border_box.y);
}

} /* namespace */

void layout_block_children(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_x,
                           float content_y,
                           float content_width,
                           float content_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height) {
    FloatTracker floats;
    float cur_y = content_y;
    float pending_margin_bottom = 0.0F;
    bool has_previous_block = false;
    std::vector<GravityBoxId> pending_inline;
    std::vector<GravityBoxId> out_of_flow;

    auto flush_inline = [&]() {
        if (pending_inline.empty()) return;
        cur_y += pending_margin_bottom;
        pending_margin_bottom = 0.0F;
        has_previous_block = false;
        layout_inline_run(tree, styles, pending_inline, floats, content_x, cur_y, content_width,
                          tree->boxes[container].style.text_align,
                          tree->boxes[container].style.direction, opts, depth);
        pending_inline.clear();
    };

    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.position == GRAVITY_POSITION_ABSOLUTE ||
            cb.style.position == GRAVITY_POSITION_FIXED) {
            out_of_flow.push_back(ch);
            continue;
        }
        if (cb.style.float_mode != GRAVITY_FLOAT_NONE) {
            flush_inline();
            layout_box_node(tree, styles, ch, content_width, content_height,
                            cb.style.width.unit != GRAVITY_LEN_AUTO, opts, depth + 1U);
            BoxRecord& fb = tree->boxes[ch];
            const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
            const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
            float fy = std::max(cur_y, floats.lowest_y_for_clear(fb.style.clear_mode));
            float avail_x = content_x;
            float avail_w = content_width;
            floats.available_band(fy, fh, content_x, content_width, avail_x, avail_w);
            while (fw > avail_w && avail_w < content_width) {
                fy += 1.0F;
                floats.available_band(fy, fh, content_x, content_width, avail_x, avail_w);
            }
            const float fx = (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                                 ? avail_x
                                 : (avail_x + avail_w - fw);
            shift_box_subtree(tree, ch, (fx + fb.margin.left) - fb.border_box.x,
                              (fy + fb.margin.top) - fb.border_box.y);
            floats.floats.push_back(FloatRect{fx, fy, fw, fh, fb.style.float_mode});
            continue;
        }

        const bool is_block =
            (cb.kind == GRAVITY_BOX_BLOCK || cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK ||
             cb.kind == GRAVITY_BOX_FLEX || cb.kind == GRAVITY_BOX_GRID ||
             cb.kind == GRAVITY_BOX_TABLE);
        if (!is_block) {
            pending_inline.push_back(ch);
            continue;
        }

        flush_inline();

        if (cb.style.clear_mode != GRAVITY_CLEAR_NONE) {
            cur_y = std::max(cur_y, floats.lowest_y_for_clear(cb.style.clear_mode));
        }

        /* Place child initially at tentative coordinate and run recursive layout */
        tree->boxes[ch].content_box.x = content_x;
        tree->boxes[ch].content_box.y = cur_y;
        layout_box_node(tree, styles, ch, content_width, content_height, true, opts, depth + 1U);

        BoxRecord& updated = tree->boxes[ch];
        const float mt = updated.margin.top;
        const float collapsed_gap = has_previous_block ? collapse_margin_pair(pending_margin_bottom, mt) : mt;
        const float final_border_y = cur_y + collapsed_gap;
        const float final_border_x = content_x + updated.margin.left;
        shift_box_subtree(tree, ch, final_border_x - updated.border_box.x,
                          final_border_y - updated.border_box.y);

        cur_y = final_border_y + updated.border_box.height;
        pending_margin_bottom = updated.margin.bottom;
        has_previous_block = true;
    }

    flush_inline();
    cur_y += pending_margin_bottom;
    out_used_height = std::max(cur_y - content_y, floats.max_bottom() - content_y);
    out_used_height = std::max(0.0F, out_used_height);

    for (const GravityBoxId oof : out_of_flow) {
        position_out_of_flow_child(tree, styles, oof, tree->boxes[container], opts, depth);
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
                     size_t depth) {
    if (box == GRAVITY_BOX_INVALID || depth > opts.max_layout_depth) return;
    BoxRecord& b = tree->boxes[box];

    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityTextMetrics tm =
            measure_text(opts, b.text, b.style.font_size_px, b.style.font_weight);
        b.content_box.width = tm.width_px;
        b.content_box.height = b.style.line_height_px;
        update_border_box_from_content(b);
        return;
    }

    if (!has_definite_width &&
        (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE)) {
        const IntrinsicSizes intr = compute_intrinsic_sizes(tree, box, opts);
        container_content_width = std::max(intr.max_content_width, intr.min_content_width);
    }

    resolve_horizontal_block_constraints(b, container_content_width);
    const float cw = b.content_box.width;

    const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
    const bool has_def_h =
        (b.style.height.unit == GRAVITY_LEN_PX ||
         (b.style.height.unit == GRAVITY_LEN_PERCENT && container_content_height > 0.0F) ||
         (b.style.height.unit == GRAVITY_LEN_CALC && container_content_height > 0.0F));
    float spec_ch = 0.0F;
    if (has_def_h) {
        spec_ch = resolve_length_px(b.style.height, container_content_height, 0.0F);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            spec_ch = std::max(0.0F, spec_ch - v_chrome);
        }
    }

    b.content_box.x += b.padding.left + b.border.left;
    b.content_box.y += b.padding.top + b.border.top;
    const float cx = b.content_box.x;
    const float cy = b.content_box.y;

    float used_h = 0.0F;
    if (b.kind == GRAVITY_BOX_FLEX) {
        layout_flex_container(tree, styles, box, cw, spec_ch, has_def_h, opts, depth, used_h);
    } else if (b.kind == GRAVITY_BOX_GRID) {
        layout_grid_container(tree, styles, box, cw, spec_ch, has_def_h, opts, depth, used_h);
    } else if (b.kind == GRAVITY_BOX_TABLE) {
        const bool table_def_w =
            has_definite_width &&
            (b.style.width.unit != GRAVITY_LEN_AUTO && b.style.width.unit != GRAVITY_LEN_NONE);
        layout_table_container(tree, styles, box, cw, spec_ch, table_def_w, opts, depth, used_h);
    } else {
        layout_block_children(tree, styles, box, cx, cy, cw, spec_ch, opts, depth, used_h);
    }

    const float raw_h = has_def_h ? spec_ch : used_h;
    tree->boxes[box].content_box.height =
        clamp_dimension(raw_h, tree->boxes[box].style.min_height, tree->boxes[box].style.max_height,
                        container_content_height);

    /* Apply position: relative visual offset after sizing children */
    BoxRecord& finalized = tree->boxes[box];
    if (finalized.style.position == GRAVITY_POSITION_RELATIVE) {
        float dx = 0.0F;
        float dy = 0.0F;
        if (finalized.style.inset.left.unit != GRAVITY_LEN_AUTO) {
            dx = resolve_length_px(finalized.style.inset.left, container_content_width, 0.0F);
        } else if (finalized.style.inset.right.unit != GRAVITY_LEN_AUTO) {
            dx = -resolve_length_px(finalized.style.inset.right, container_content_width, 0.0F);
        }
        if (finalized.style.inset.top.unit != GRAVITY_LEN_AUTO) {
            dy = resolve_length_px(finalized.style.inset.top, container_content_height, 0.0F);
        } else if (finalized.style.inset.bottom.unit != GRAVITY_LEN_AUTO) {
            dy = -resolve_length_px(finalized.style.inset.bottom, container_content_height, 0.0F);
        }
        shift_box_subtree(tree, box, dx, dy);
    }

    update_border_box_from_content(tree->boxes[box]);
}

} /* namespace gravity::layout_internal */
