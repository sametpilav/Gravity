#include "gravity/paint/paint.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <new>
#include <string>
#include <vector>

struct StoredNodeImage {
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
};

struct GravityDisplayList {
    const GravityAllocator* allocator = nullptr;
    std::vector<GravityPaintCommand> commands;
    std::deque<std::string> text_storage;
    std::deque<StoredNodeImage> images;
};

namespace {

constexpr float kUnionEpsilon = 0.05F;

const StoredNodeImage* find_node_image(const GravityDisplayList* list, GravityNodeId node) noexcept {
    if (list == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    for (const auto& img : list->images) {
        if (img.dom_node == node && !img.rgba.empty() && img.width > 0U && img.height > 0U) {
            return &img;
        }
    }
    return nullptr;
}

bool has_non_zero_borders(const GravityEdgeSizes& e) noexcept {
    return e.top > 0.0F || e.right > 0.0F || e.bottom > 0.0F || e.left > 0.0F;
}

bool is_stacking_context(const GravityLayoutBoxView& v) noexcept {
    if (v.parent == GRAVITY_BOX_INVALID) return true;
    if (v.style.position != GRAVITY_POSITION_STATIC && v.style.has_z_index) return true;
    if (v.style.transform.has_transform) return true;
    return v.style.opacity < 1.0F;
}

void emit_box_self_paint(const GravityLayoutTree* layout,
                         const GravityLayoutBoxView& v,
                         GravityDisplayList* list) {
    if (v.style.visibility != GRAVITY_VISIBILITY_VISIBLE) return;

    if (v.kind == GRAVITY_BOX_TEXT && v.text.data != nullptr && v.text.length > 0U &&
        v.style.color.a > 0U) {
        list->text_storage.emplace_back(v.text.data, v.text.length);
        const std::string& stored = list->text_storage.back();
        GravityPaintCommand cmd{};
        cmd.kind = GRAVITY_PAINT_DRAW_TEXT;
        cmd.rect = v.content_box;
        cmd.font_size_px = v.style.font_size_px;
        cmd.font_weight = v.style.font_weight;
        cmd.color = v.style.color;
        cmd.text = GravityStrSpan{stored.data(), stored.size()};
        cmd.dom_node = v.dom_node;
        list->commands.push_back(cmd);
        return;
    }

    if (v.border_box.width <= 0.0F || v.border_box.height <= 0.0F) {
        (void)layout;
        return;
    }

    if (v.style.box_shadow.has_shadow) {
        GravityPaintCommand sh{};
        sh.kind = GRAVITY_PAINT_BOX_SHADOW;
        sh.rect = v.border_box;
        sh.radii = v.style.border_radius;
        sh.box_shadow = v.style.box_shadow;
        sh.dom_node = v.dom_node;
        list->commands.push_back(sh);
    }

    if (v.style.background_color.a > 0U) {
        GravityPaintCommand bg{};
        bg.kind = GRAVITY_PAINT_FILL_RECT;
        bg.rect = v.border_box;
        bg.radii = v.style.border_radius;
        bg.color = v.style.background_color;
        bg.dom_node = v.dom_node;
        list->commands.push_back(bg);
    }

    if (v.style.background_gradient.has_gradient && v.style.background_gradient.stop_count >= 2U) {
        GravityPaintCommand gr{};
        gr.kind = GRAVITY_PAINT_LINEAR_GRADIENT;
        gr.rect = v.border_box;
        gr.radii = v.style.border_radius;
        gr.gradient = v.style.background_gradient;
        gr.dom_node = v.dom_node;
        list->commands.push_back(gr);
    }

    if (const StoredNodeImage* img = find_node_image(list, v.dom_node)) {
        GravityPaintCommand im{};
        im.kind = GRAVITY_PAINT_DRAW_IMAGE;
        im.rect = v.content_box.width > 0.0F && v.content_box.height > 0.0F ? v.content_box
                                                                            : v.border_box;
        im.radii = v.style.border_radius;
        im.image_rgba = img->rgba.data();
        im.image_width = img->width;
        im.image_height = img->height;
        im.dom_node = v.dom_node;
        list->commands.push_back(im);
    }

    if (has_non_zero_borders(v.border)) {
        GravityPaintCommand brd{};
        brd.kind = GRAVITY_PAINT_STROKE_BORDER;
        brd.rect = v.border_box;
        brd.border_widths = v.border;
        brd.radii = v.style.border_radius;
        for (size_t e = 0U; e < 4U; ++e) brd.border_styles[e] = v.style.border_style[e];
        brd.border_colors[0] = v.style.border_top_color;
        brd.border_colors[1] = v.style.border_right_color;
        brd.border_colors[2] = v.style.border_bottom_color;
        brd.border_colors[3] = v.style.border_left_color;
        brd.dom_node = v.dom_node;
        list->commands.push_back(brd);
    }
}

void collect_paint_tree(const GravityLayoutTree* layout,
                        GravityBoxId box,
                        GravityDisplayList* list) {
    GravityLayoutBoxView v{};
    if (!gravity_layout_get_box(layout, box, &v)) return;
    if (v.kind == GRAVITY_BOX_NONE) return;

    const bool pushed_transform = v.style.transform.has_transform;
    if (pushed_transform) {
        GravityPaintCommand xf{};
        xf.kind = GRAVITY_PAINT_PUSH_TRANSFORM;
        xf.rect = v.border_box;
        xf.transform = v.style.transform;
        xf.dom_node = v.dom_node;
        list->commands.push_back(xf);
    }

    const bool pushed_opacity = (v.style.opacity < 1.0F);
    if (pushed_opacity) {
        GravityPaintCommand op{};
        op.kind = GRAVITY_PAINT_PUSH_OPACITY;
        op.opacity = v.style.opacity;
        op.dom_node = v.dom_node;
        list->commands.push_back(op);
    }

    const bool pushed_clip =
        (v.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
         v.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
    emit_box_self_paint(layout, v, list);

    if (pushed_clip) {
        GravityPaintCommand cl{};
        cl.kind = GRAVITY_PAINT_PUSH_CLIP;
        cl.rect = v.content_box;
        cl.radii = v.style.border_radius;
        cl.dom_node = v.dom_node;
        list->commands.push_back(cl);
    }

    /* CSS 2.2 Appendix E: separate negative z-index, in-flow/float/z=0, and positive z-index children */
    std::vector<std::pair<int32_t, GravityBoxId>> neg_z;
    std::vector<GravityBoxId> normal_children;
    std::vector<std::pair<int32_t, GravityBoxId>> pos_z;

    for (GravityBoxId ch = v.first_child; ch != GRAVITY_BOX_INVALID;) {
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, ch, &cv)) break;
        if (is_stacking_context(cv) && cv.style.has_z_index && cv.style.z_index < 0) {
            neg_z.emplace_back(cv.style.z_index, ch);
        } else if (is_stacking_context(cv) && cv.style.has_z_index && cv.style.z_index > 0) {
            pos_z.emplace_back(cv.style.z_index, ch);
        } else {
            normal_children.push_back(ch);
        }
        ch = cv.next_sibling;
    }

    auto sort_z = [](const auto& a, const auto& b) { return a.first < b.first; };
    std::stable_sort(neg_z.begin(), neg_z.end(), sort_z);
    std::stable_sort(pos_z.begin(), pos_z.end(), sort_z);

    for (const auto& [z, ch] : neg_z) {
        (void)z;
        collect_paint_tree(layout, ch, list);
    }
    for (const GravityBoxId ch : normal_children) {
        collect_paint_tree(layout, ch, list);
    }
    for (const auto& [z, ch] : pos_z) {
        (void)z;
        collect_paint_tree(layout, ch, list);
    }

    if (pushed_clip) {
        GravityPaintCommand popc{};
        popc.kind = GRAVITY_PAINT_POP_CLIP;
        list->commands.push_back(popc);
    }
    if (pushed_opacity) {
        GravityPaintCommand popo{};
        popo.kind = GRAVITY_PAINT_POP_OPACITY;
        list->commands.push_back(popo);
    }
    if (pushed_transform) {
        GravityPaintCommand popxf{};
        popxf.kind = GRAVITY_PAINT_POP_TRANSFORM;
        list->commands.push_back(popxf);
    }
}

bool rect_equal(const GravityRect& a, const GravityRect& b) noexcept {
    return std::fabs(a.x - b.x) < kUnionEpsilon && std::fabs(a.y - b.y) < kUnionEpsilon &&
           std::fabs(a.width - b.width) < kUnionEpsilon &&
           std::fabs(a.height - b.height) < kUnionEpsilon;
}

bool color_equal(GravityCssColor a, GravityCssColor b) noexcept {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

GravityRect union_rect(const GravityRect& a, const GravityRect& b, bool a_empty) noexcept {
    if (a_empty) return b;
    const float x0 = std::min(a.x, b.x);
    const float y0 = std::min(a.y, b.y);
    const float x1 = std::max(a.x + a.width, b.x + b.width);
    const float y1 = std::max(a.y + a.height, b.y + b.height);
    return GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
}

} /* namespace */

extern "C" {

GravityStatus gravity_paint_build_display_list_ex(const GravityLayoutTree* layout,
                                                  const GravityNodeImageBinding* images,
                                                  size_t image_count,
                                                  const GravityAllocator* allocator,
                                                  GravityDisplayList** out_list) {
    if (layout == nullptr || out_list == nullptr || (images == nullptr && image_count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_list = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityDisplayList), alignof(GravityDisplayList));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* list = new (mem) GravityDisplayList();
    list->allocator = alloc;

    for (size_t i = 0U; i < image_count; ++i) {
        const auto& b = images[i];
        if (b.dom_node == GRAVITY_NODE_INVALID || b.rgba == nullptr || b.width == 0U || b.height == 0U) {
            continue;
        }
        size_t need = 0U;
        if (!gravity_checked_mul_size(static_cast<size_t>(b.width), static_cast<size_t>(b.height), &need) ||
            !gravity_checked_mul_size(need, 4U, &need) || b.rgba_len < need) {
            continue;
        }
        StoredNodeImage st;
        st.dom_node = b.dom_node;
        st.width = b.width;
        st.height = b.height;
        st.rgba.assign(b.rgba, b.rgba + need);
        list->images.push_back(std::move(st));
    }

    const GravityBoxId root = gravity_layout_root_box(layout);
    if (root != GRAVITY_BOX_INVALID) {
        collect_paint_tree(layout, root, list);
    }
    *out_list = list;
    return GRAVITY_OK;
}

GravityStatus gravity_paint_build_display_list(const GravityLayoutTree* layout,
                                               const GravityAllocator* allocator,
                                               GravityDisplayList** out_list) {
    return gravity_paint_build_display_list_ex(layout, nullptr, 0U, allocator, out_list);
}

void gravity_display_list_destroy(GravityDisplayList* list) {
    if (list == nullptr) return;
    const GravityAllocator* alloc = list->allocator;
    list->~GravityDisplayList();
    gravity_free_aligned(alloc, list, sizeof(GravityDisplayList), alignof(GravityDisplayList));
}

size_t gravity_display_list_command_count(const GravityDisplayList* list) {
    return list != nullptr ? list->commands.size() : 0U;
}

bool gravity_display_list_get_command(const GravityDisplayList* list,
                                      size_t index,
                                      GravityPaintCommand* out_cmd) {
    if (list == nullptr || out_cmd == nullptr || index >= list->commands.size()) {
        return false;
    }
    *out_cmd = list->commands[index];
    return true;
}

void gravity_display_list_replay(const GravityDisplayList* list, const GravityRenderPort* port) {
    if (list == nullptr || port == nullptr) return;
    for (const GravityPaintCommand& cmd : list->commands) {
        switch (cmd.kind) {
            case GRAVITY_PAINT_PUSH_CLIP:
                if (port->push_clip != nullptr) port->push_clip(&cmd.rect, port->user_ctx);
                break;
            case GRAVITY_PAINT_POP_CLIP:
                if (port->pop_clip != nullptr) port->pop_clip(port->user_ctx);
                break;
            case GRAVITY_PAINT_FILL_RECT:
                if (port->fill_rect != nullptr) {
                    port->fill_rect(&cmd.rect, &cmd.radii, cmd.color, port->user_ctx);
                }
                break;
            case GRAVITY_PAINT_DRAW_TEXT:
                if (port->draw_text != nullptr) {
                    port->draw_text(&cmd.rect, cmd.text.data, cmd.text.length, cmd.font_size_px,
                                    cmd.font_weight, cmd.color, port->user_ctx);
                }
                break;
            default:
                break;
        }
    }
}

GravityDamageRegion gravity_paint_compute_damage(const GravityLayoutTree* prev_layout,
                                                 const GravityLayoutTree* next_layout,
                                                 uint32_t viewport_width,
                                                 uint32_t viewport_height) {
    GravityDamageRegion region{};
    region.is_empty = true;

    if (prev_layout == nullptr && next_layout == nullptr) {
        return region;
    }
    if (prev_layout == nullptr || next_layout == nullptr) {
        region.is_empty = false;
        region.bounds =
            GravityRect{0.0F, 0.0F, static_cast<float>(viewport_width), static_cast<float>(viewport_height)};
    } else {
        const size_t n_prev = gravity_layout_box_count(prev_layout);
        const size_t n_next = gravity_layout_box_count(next_layout);
        const size_t n_max = std::max(n_prev, n_next);
        for (size_t i = 1U; i <= n_max; ++i) {
            const GravityBoxId id = static_cast<GravityBoxId>(i);
            GravityLayoutBoxView a{};
            GravityLayoutBoxView b{};
            const bool has_a = gravity_layout_get_box(prev_layout, id, &a);
            const bool has_b = gravity_layout_get_box(next_layout, id, &b);
            if (!has_a && has_b) {
                region.bounds = union_rect(region.bounds, b.border_box, region.is_empty);
                region.is_empty = false;
            } else if (has_a && !has_b) {
                region.bounds = union_rect(region.bounds, a.border_box, region.is_empty);
                region.is_empty = false;
            } else if (has_a && has_b) {
                const bool changed = !rect_equal(a.border_box, b.border_box) ||
                                     !color_equal(a.style.background_color, b.style.background_color) ||
                                     !color_equal(a.style.color, b.style.color);
                if (changed) {
                    region.bounds = union_rect(region.bounds, a.border_box, region.is_empty);
                    region.is_empty = false;
                    region.bounds = union_rect(region.bounds, b.border_box, region.is_empty);
                }
            }
        }
    }

    if (!region.is_empty) {
        const float max_w = static_cast<float>(viewport_width);
        const float max_h = static_cast<float>(viewport_height);
        const float x0 = std::clamp(region.bounds.x, 0.0F, max_w);
        const float y0 = std::clamp(region.bounds.y, 0.0F, max_h);
        const float x1 = std::clamp(region.bounds.x + region.bounds.width, 0.0F, max_w);
        const float y1 = std::clamp(region.bounds.y + region.bounds.height, 0.0F, max_h);
        region.bounds = GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
        if (region.bounds.width <= 0.0F || region.bounds.height <= 0.0F) {
            region.is_empty = true;
        } else {
            const float tile = static_cast<float>(GRAVITY_PAINT_TILE_SIZE);
            const size_t tx0 = static_cast<size_t>(std::floor(x0 / tile));
            const size_t ty0 = static_cast<size_t>(std::floor(y0 / tile));
            const size_t tx1 = static_cast<size_t>(std::ceil(x1 / tile));
            const size_t ty1 = static_cast<size_t>(std::ceil(y1 / tile));
            region.dirty_tile_count = (tx1 > tx0 ? tx1 - tx0 : 1U) * (ty1 > ty0 ? ty1 - ty0 : 1U);
        }
    }
    return region;
}

} /* extern "C" */
