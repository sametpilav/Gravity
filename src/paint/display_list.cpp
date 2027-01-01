#include "gravity/paint/paint.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <utility>
#include <vector>

struct StoredNodeImage {
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    uint8_t pseudo_kind = 0U;
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
};

struct GravityDisplayList {
    const GravityAllocator* allocator = nullptr;
    GravityBoxId propagated_bg_box = GRAVITY_BOX_INVALID;
    GravityBoxId propagated_overflow_box = GRAVITY_BOX_INVALID;
    bool enable_scrollbar_chrome = false;
    std::vector<GravityPaintCommand> commands;
    std::deque<std::string> text_storage;
    std::deque<StoredNodeImage> images;
};

namespace {

constexpr float kUnionEpsilon = 0.05F;
constexpr float kClipUnboundedHalfExtentPx = 1.0e6F;
constexpr float kBothSidesMultiplier = 2.0F;
constexpr float kIdentityFilterValue = 1.0F;
constexpr float kBgNearZeroTileMinPx = 1.0F;
constexpr float kBgPctDivisor = 100.0F;
constexpr float kBgRatioDimEps = 1.0e-5F;
constexpr float kBgFitEpsPx = 0.01F;
constexpr double kMinTileStridePxD = 1.0e-6;
constexpr double kTileGridMarginTiles = 2.0;
constexpr uint32_t kMaxBgTiles = 4096U;
constexpr size_t kMaxAnonPreserve3dWalk = 16U;
constexpr size_t kRgbaChannelCount = 4U;
constexpr size_t kRgbaRedOffset = 0U;
constexpr size_t kRgbaGreenOffset = 1U;
constexpr size_t kRgbaBlueOffset = 2U;
constexpr size_t kRgbaAlphaOffset = 3U;
constexpr uint8_t kLegacyBgClipPaddingBox = 1U;
constexpr uint8_t kLegacyBgClipContentBox = 2U;
constexpr uint8_t kLegacyBgClipText = 3U;
constexpr uint8_t kLegacyBgClipBorderArea = 4U;
constexpr uint8_t kContainPaintFlag = static_cast<uint8_t>(GRAVITY_CONTAIN_PAINT);
constexpr uint8_t kContainBlocksViewportProp =
    static_cast<uint8_t>(GRAVITY_CONTAIN_PAINT | GRAVITY_CONTAIN_LAYOUT);
constexpr GravityCssBoxArea kClipPathMarginBoxArea = GRAVITY_BOX_AREA_TEXT;

const StoredNodeImage* find_node_image(const GravityDisplayList* list,
                                       GravityNodeId node,
                                       uint8_t pseudo_kind) noexcept {
    if (list == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    for (const auto& img : list->images) {
        if (img.dom_node == node && img.pseudo_kind == pseudo_kind && !img.rgba.empty() &&
            img.width > 0U && img.height > 0U) {
            return &img;
        }
    }
    return nullptr;
}

bool has_non_zero_borders(const GravityEdgeSizes& e) noexcept {
    return e.top > 0.0F || e.right > 0.0F || e.bottom > 0.0F || e.left > 0.0F;
}

constexpr float kPaintFilterEps = 1.0F / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
constexpr float kPaintDefaultGradCenterPct = 50.0F;

GravityRect snap_rect_edges(const GravityRect& r) noexcept {
    const float x0 = std::round(r.x);
    const float y0 = std::round(r.y);
    if (r.width <= 0.0F || r.height <= 0.0F) {
        return GravityRect{x0, y0, r.width > 0.0F ? std::max(0.0F, std::round(r.x + r.width) - x0) : 0.0F,
                           r.height > 0.0F ? std::max(0.0F, std::round(r.y + r.height) - y0) : 0.0F};
    }
    const float x1 = std::max(x0, std::round(r.x + r.width));
    const float y1 = std::max(y0, std::round(r.y + r.height));
    return GravityRect{x0, y0, x1 - x0, y1 - y0};
}

bool is_filter_active(const GravityCssFilter& f) noexcept {
    return f.blur_px > 0.0F || std::fabs(f.brightness - 1.0F) > kPaintFilterEps ||
           std::fabs(f.contrast - 1.0F) > kPaintFilterEps || f.grayscale > 0.0F ||
           std::fabs(f.opacity - 1.0F) > kPaintFilterEps || f.has_drop_shadow;
}

bool has_layer_fx(const GravityComputedStyleExt* ext) noexcept {
    if (ext == nullptr) return false;
    return ext->mix_blend_mode != GRAVITY_BLEND_NORMAL || ext->isolate ||
           ext->has_mask_gradient || ext->mask_image_url[0] != '\0' ||
           is_filter_active(ext->filter);
}

bool subtree_has_mix_blend_mode(const GravityLayoutTree* layout, GravityBoxId root) noexcept {
    if (layout == nullptr || root == GRAVITY_BOX_INVALID) return false;
    std::vector<GravityBoxId> st;
    st.push_back(root);
    while (!st.empty()) {
        const GravityBoxId cur = st.back();
        st.pop_back();
        if (const GravityComputedStyleExt* ext = gravity_layout_box_style_ext(layout, cur);
            ext != nullptr && ext->mix_blend_mode != GRAVITY_BLEND_NORMAL) {
            return true;
        }
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, cur, &cv)) continue;
        for (GravityBoxId ch = cv.first_child; ch != GRAVITY_BOX_INVALID;) {
            st.push_back(ch);
            GravityLayoutBoxView chv{};
            if (!gravity_layout_get_box(layout, ch, &chv)) break;
            ch = chv.next_sibling;
        }
    }
    return false;
}

/* CSS Transforms 1 §2: transform/perspective/transform-style only apply to transformable boxes (not inline). */
bool is_transformable_box(const GravityLayoutBoxView& v) noexcept {
    return v.kind != GRAVITY_BOX_INLINE && v.kind != GRAVITY_BOX_TEXT;
}

/* CSS Masking 1 §8: legacy clip: rect(...) uses negative inset_radius sentinel and does not create a stacking context. */
bool is_legacy_non_stacking_clip(const GravityComputedStyleExt* ext) noexcept {
    return ext != nullptr && ext->clip_path.kind == GRAVITY_CLIP_PATH_INSET &&
           ext->clip_path.inset_radius < 0.0F;
}

/* CSS Transforms 2 §6.1: grouping properties force used transform-style to flat.
   Anonymous boxes (dom_node == INVALID, e.g. anonymous table wrappers) do not flatten an active 3D context. */
bool has_preserve_3d_flattening_property(const GravityLayoutBoxView& v,
                                         const GravityComputedStyleExt* ext) noexcept {
    if (v.style.opacity < 1.0F) return true;
    if (v.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
        v.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) return true;
    if (ext == nullptr) return false;
    if (is_filter_active(ext->filter) || is_filter_active(ext->backdrop_filter)) return true;
    if (ext->clip_path.kind != GRAVITY_CLIP_PATH_NONE) return true;
    if (ext->has_mask_gradient || ext->mask_image_url[0] != '\0') return true;
    if (ext->mix_blend_mode != GRAVITY_BLEND_NORMAL || ext->isolate) return true;
    if ((ext->contain_flags & kContainPaintFlag) != 0U) return true;
    return false;
}

bool effective_preserve_3d(const GravityLayoutTree* layout,
                           const GravityLayoutBoxView& v,
                           const GravityComputedStyleExt* ext) noexcept {
    if (!is_transformable_box(v)) return false;
    if (has_preserve_3d_flattening_property(v, ext)) return false;
    if (ext != nullptr && ext->transform_3d.preserve_3d) return true;
    if (v.dom_node != GRAVITY_NODE_INVALID || layout == nullptr) return false;
    GravityBoxId anc = v.parent;
    for (size_t step = 0U; step < kMaxAnonPreserve3dWalk && anc != GRAVITY_BOX_INVALID; ++step) {
        GravityLayoutBoxView av{};
        if (!gravity_layout_get_box(layout, anc, &av)) return false;
        const GravityComputedStyleExt* aext = gravity_layout_box_style_ext(layout, anc);
        if (!is_transformable_box(av) || has_preserve_3d_flattening_property(av, aext)) return false;
        if (aext != nullptr && aext->transform_3d.preserve_3d) return true;
        if (av.dom_node != GRAVITY_NODE_INVALID) return false;
        anc = av.parent;
    }
    return false;
}

bool parent_is_preserve_3d(const GravityLayoutTree* layout,
                           const GravityLayoutBoxView& v) noexcept {
    if (v.parent == GRAVITY_BOX_INVALID) return false;
    GravityLayoutBoxView pv{};
    if (!gravity_layout_get_box(layout, v.parent, &pv)) return false;
    const GravityComputedStyleExt* pext = gravity_layout_box_style_ext(layout, v.parent);
    return effective_preserve_3d(layout, pv, pext);
}

bool is_stacking_context(const GravityLayoutTree* layout,
                         GravityBoxId box,
                         const GravityLayoutBoxView& v,
                         const GravityComputedStyleExt* ext) noexcept {
    if (v.parent == GRAVITY_BOX_INVALID) return true;
    if (v.style.position == GRAVITY_POSITION_FIXED || v.style.position == GRAVITY_POSITION_STICKY) return true;
    if (v.style.position != GRAVITY_POSITION_STATIC && v.style.has_z_index) return true;
    if (v.parent != GRAVITY_BOX_INVALID) {
        GravityLayoutBoxView pv{};
        if (gravity_layout_get_box(layout, v.parent, &pv)) {
            if ((pv.kind == GRAVITY_BOX_FLEX || pv.kind == GRAVITY_BOX_GRID) && v.style.has_z_index) {
                return true;
            }
            const GravityComputedStyleExt* pext = gravity_layout_box_style_ext(layout, v.parent);
            if (effective_preserve_3d(layout, pv, pext) && v.kind != GRAVITY_BOX_TEXT) {
                return true;
            }
        }
    }
    const bool transformable = is_transformable_box(v);
    if (v.style.opacity < 1.0F || (transformable && v.style.transform.has_transform)) return true;
    if (ext != nullptr) {
        if (transformable &&
            (ext->transform_3d.has_3d || ext->transform_3d.has_pct_translate ||
             ext->transform_3d.preserve_3d || ext->transform_3d.child_perspective_px > 0.0F ||
             ext->transform_3d.backface_hidden)) {
            return true;
        }
        if (ext->mix_blend_mode != GRAVITY_BLEND_NORMAL ||
            ext->isolate ||
            (ext->clip_path.kind != GRAVITY_CLIP_PATH_NONE && !is_legacy_non_stacking_clip(ext)) ||
            ext->has_mask_gradient || ext->mask_image_url[0] != '\0' ||
            is_filter_active(ext->filter) ||
            is_filter_active(ext->backdrop_filter)) {
            return true;
        }
    }
    (void)box;
    return false;
}

void sort_paint_children_by_order(const GravityLayoutTree* layout,
                                  GravityBoxKind parent_kind,
                                  std::vector<GravityBoxId>& children) {
    if (parent_kind != GRAVITY_BOX_FLEX && parent_kind != GRAVITY_BOX_GRID) return;
    if (children.size() < 2U) return;
    std::vector<size_t> inflow_indices;
    std::vector<std::pair<int32_t, GravityBoxId>> inflow_items;
    inflow_indices.reserve(children.size());
    inflow_items.reserve(children.size());
    for (size_t i = 0U; i < children.size(); ++i) {
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, children[i], &cv)) continue;
        if (cv.style.position == GRAVITY_POSITION_ABSOLUTE ||
            cv.style.position == GRAVITY_POSITION_FIXED) {
            continue;
        }
        inflow_indices.push_back(i);
        inflow_items.emplace_back(cv.style.order, children[i]);
    }
    if (inflow_items.size() < 2U) return;
    std::stable_sort(inflow_items.begin(), inflow_items.end(),
                     [](const auto& a, const auto& b) noexcept { return a.first < b.first; });
    for (size_t k = 0U; k < inflow_indices.size(); ++k) {
        children[inflow_indices[k]] = inflow_items[k].second;
    }
}

GravityRect compute_padding_box(const GravityLayoutBoxView& v) noexcept {
    return GravityRect{
        v.border_box.x + v.border.left,
        v.border_box.y + v.border.top,
        std::max(0.0F, v.border_box.width - v.border.left - v.border.right),
        std::max(0.0F, v.border_box.height - v.border.top - v.border.bottom)};
}

bool has_any_corner_radius(const GravityCssCornerRadii& r) noexcept {
    return r.top_left > 0.0F || r.top_right > 0.0F ||
           r.bottom_right > 0.0F || r.bottom_left > 0.0F;
}

/* CSS Backgrounds 3 §4.5: proportionally scale overlapping border radii to fit box dimensions. */
GravityCssCornerRadii clamp_corner_radii_for_box(const GravityCssCornerRadii& r,
                                                 float box_w,
                                                 float box_h) noexcept {
    GravityCssCornerRadii out{
        std::max(0.0F, r.top_left), std::max(0.0F, r.top_right),
        std::max(0.0F, r.bottom_right), std::max(0.0F, r.bottom_left)};
    if (!has_any_corner_radius(out)) return out;
    if (box_w <= 0.0F || box_h <= 0.0F) return GravityCssCornerRadii{};
    float f = 1.0F;
    const float sum_top = out.top_left + out.top_right;
    const float sum_bot = out.bottom_left + out.bottom_right;
    const float sum_left = out.top_left + out.bottom_left;
    const float sum_right = out.top_right + out.bottom_right;
    if (sum_top > 0.0F) f = std::min(f, box_w / sum_top);
    if (sum_bot > 0.0F) f = std::min(f, box_w / sum_bot);
    if (sum_left > 0.0F) f = std::min(f, box_h / sum_left);
    if (sum_right > 0.0F) f = std::min(f, box_h / sum_right);
    if (f < 1.0F) {
        out.top_left *= f;
        out.top_right *= f;
        out.bottom_right *= f;
        out.bottom_left *= f;
    }
    return out;
}

/* CSS Backgrounds 3 §7.1 / CSS Shapes 1 §6.1 / CSS Overflow 3 §4.1:
   Outward corner radius expansion with cubic coverage curve when 0 < r < margin. */
float expand_corner_radius_outward(float used_r, float margin_px) noexcept {
    if (used_r <= 0.0F) return 0.0F;
    if (margin_px <= 0.0F) return std::max(0.0F, used_r + margin_px);
    if (used_r >= margin_px) return used_r + margin_px;
    const float ratio_m1 = (used_r / margin_px) - 1.0F;
    return used_r + margin_px * (1.0F + ratio_m1 * ratio_m1 * ratio_m1);
}

GravityCssCornerRadii expand_corner_radii_outward(const GravityCssCornerRadii& used_base,
                                                  const GravityEdgeSizes& exp) noexcept {
    return GravityCssCornerRadii{
        expand_corner_radius_outward(used_base.top_left, std::max(exp.left, exp.top)),
        expand_corner_radius_outward(used_base.top_right, std::max(exp.right, exp.top)),
        expand_corner_radius_outward(used_base.bottom_right, std::max(exp.right, exp.bottom)),
        expand_corner_radius_outward(used_base.bottom_left, std::max(exp.left, exp.bottom))};
}

GravityCssCornerRadii compute_inner_radii(const GravityCssCornerRadii& outer,
                                          float box_w,
                                          float box_h,
                                          const GravityEdgeSizes& b) noexcept {
    const GravityCssCornerRadii clamped = clamp_corner_radii_for_box(outer, box_w, box_h);
    GravityCssCornerRadii in{};
    in.top_left = std::max(0.0F, clamped.top_left - std::max(b.left, b.top));
    in.top_right = std::max(0.0F, clamped.top_right - std::max(b.right, b.top));
    in.bottom_right = std::max(0.0F, clamped.bottom_right - std::max(b.right, b.bottom));
    in.bottom_left = std::max(0.0F, clamped.bottom_left - std::max(b.left, b.bottom));
    return in;
}

GravityPaintOpKind gradient_op_for_kind(GravityCssGradientKind k) noexcept {
    switch (k) {
        case GRAVITY_GRADIENT_RADIAL: return GRAVITY_PAINT_RADIAL_GRADIENT;
        case GRAVITY_GRADIENT_CONIC: return GRAVITY_PAINT_CONIC_GRADIENT;
        case GRAVITY_GRADIENT_LINEAR:
        default: return GRAVITY_PAINT_LINEAR_GRADIENT;
    }
}

const StoredNodeImage* find_box_bg_url_image(const GravityLayoutBoxView& v,
                                             const GravityComputedStyleExt* ext,
                                             const GravityDisplayList* list) noexcept {
    const GravityNodeId bg_node = (v.pseudo_kind != 0U) ? v.pseudo_host_node : v.dom_node;
    if (bg_node == GRAVITY_NODE_INVALID) return nullptr;
    const uint8_t bg_role =
        (v.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE))
            ? static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE_BACKGROUND)
            : (v.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER))
                  ? static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER_BACKGROUND)
                  : static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND);
    const StoredNodeImage* bg_img = find_node_image(list, bg_node, bg_role);
    if (bg_img == nullptr) return nullptr;
    if (ext != nullptr && ext->border_image.active && ext->border_image.has_source_url) {
        bool has_bg_layer_url = false;
        for (uint8_t li = 0U; li < ext->extra_bg_layer_count; ++li) {
            if (ext->bg_layers[li].active && !ext->bg_layers[li].gradient.has_gradient) {
                has_bg_layer_url = true;
                break;
            }
        }
        if (!has_bg_layer_url) return nullptr;
    }
    return bg_img;
}

bool box_has_canvas_background(const GravityLayoutBoxView& v,
                               const GravityComputedStyleExt* ext,
                               const GravityDisplayList* list) noexcept {
    if (v.style.background_color.a > 0U) return true;
    if (v.style.background_gradient.has_gradient && v.style.background_gradient.stop_count >= 1U) {
        return true;
    }
    if (ext != nullptr && ext->extra_bg_layer_count > 0U) {
        for (uint8_t li = 0U; li < ext->extra_bg_layer_count; ++li) {
            const GravityCssBackgroundLayer& l = ext->bg_layers[li];
            if (l.active && l.gradient.has_gradient && l.gradient.stop_count >= 1U) {
                return true;
            }
        }
    }
    if (find_box_bg_url_image(v, ext, list) != nullptr) return true;
    return false;
}

void resolve_bg_repeat_axes(const GravityCssBackgroundLayer* bl,
                            GravityCssBgRepeatAxis& out_rx,
                            GravityCssBgRepeatAxis& out_ry) noexcept {
    if (bl == nullptr) {
        out_rx = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        out_ry = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        return;
    }
    if (bl->repeat_x != GRAVITY_BG_REPEAT_AXIS_INHERIT || bl->repeat_y != GRAVITY_BG_REPEAT_AXIS_INHERIT) {
        out_rx = (bl->repeat_x != GRAVITY_BG_REPEAT_AXIS_INHERIT) ? bl->repeat_x : GRAVITY_BG_REPEAT_AXIS_REPEAT;
        out_ry = (bl->repeat_y != GRAVITY_BG_REPEAT_AXIS_INHERIT) ? bl->repeat_y : GRAVITY_BG_REPEAT_AXIS_REPEAT;
        return;
    }
    switch (bl->repeat) {
        case GRAVITY_BG_NO_REPEAT:
            out_rx = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
            out_ry = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
            break;
        case GRAVITY_BG_REPEAT_X:
            out_rx = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            out_ry = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
            break;
        case GRAVITY_BG_REPEAT_Y:
            out_rx = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
            out_ry = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            break;
        case GRAVITY_BG_REPEAT_ROUND:
            out_rx = GRAVITY_BG_REPEAT_AXIS_ROUND;
            out_ry = GRAVITY_BG_REPEAT_AXIS_ROUND;
            break;
        case GRAVITY_BG_REPEAT_SPACE:
            out_rx = GRAVITY_BG_REPEAT_AXIS_SPACE;
            out_ry = GRAVITY_BG_REPEAT_AXIS_SPACE;
            break;
        case GRAVITY_BG_REPEAT:
        default:
            out_rx = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            out_ry = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            break;
    }
}

GravityCssBoxArea box_area_from_legacy_clip(uint8_t clip_mode) noexcept {
    switch (clip_mode) {
        case kLegacyBgClipPaddingBox: return GRAVITY_BOX_AREA_PADDING_BOX;
        case kLegacyBgClipContentBox: return GRAVITY_BOX_AREA_CONTENT_BOX;
        case kLegacyBgClipText: return GRAVITY_BOX_AREA_TEXT;
        case kLegacyBgClipBorderArea: return GRAVITY_BOX_AREA_STROKE_BOX;
        default: return GRAVITY_BOX_AREA_BORDER_BOX;
    }
}

GravityRect compute_box_area_rect(const GravityLayoutBoxView& v, GravityCssBoxArea area) noexcept {
    switch (area) {
        case GRAVITY_BOX_AREA_PADDING_BOX: return compute_padding_box(v);
        case GRAVITY_BOX_AREA_CONTENT_BOX: return v.content_box;
        case GRAVITY_BOX_AREA_BORDER_BOX:
        case GRAVITY_BOX_AREA_TEXT:
        case GRAVITY_BOX_AREA_STROKE_BOX:
        default: return v.border_box;
    }
}

GravityCssCornerRadii compute_box_area_radii(const GravityLayoutBoxView& v, GravityCssBoxArea area) noexcept {
    switch (area) {
        case GRAVITY_BOX_AREA_PADDING_BOX:
            return compute_inner_radii(v.style.border_radius, v.border_box.width, v.border_box.height, v.border);
        case GRAVITY_BOX_AREA_CONTENT_BOX:
            return compute_inner_radii(
                v.style.border_radius, v.border_box.width, v.border_box.height,
                GravityEdgeSizes{v.border.top + v.padding.top, v.border.right + v.padding.right,
                                 v.border.bottom + v.padding.bottom, v.border.left + v.padding.left});
        case GRAVITY_BOX_AREA_BORDER_BOX:
        case GRAVITY_BOX_AREA_TEXT:
        case GRAVITY_BOX_AREA_STROKE_BOX:
        default:
            return clamp_corner_radii_for_box(v.style.border_radius, v.border_box.width, v.border_box.height);
    }
}

GravityPaintCommand make_clip_path_command(const GravityLayoutBoxView& v,
                                           const GravityCssClipPath& cp_spec) noexcept {
    GravityPaintCommand cp{};
    cp.kind = GRAVITY_PAINT_PUSH_CLIP_PATH;
    const GravityCssBoxArea rbox = cp_spec.reference_box;
    if (rbox == GRAVITY_BOX_AREA_PADDING_BOX) {
        cp.rect = compute_padding_box(v);
        cp.radii = compute_inner_radii(v.style.border_radius, v.border_box.width, v.border_box.height, v.border);
    } else if (rbox == GRAVITY_BOX_AREA_CONTENT_BOX || rbox == GRAVITY_BOX_AREA_FILL_BOX) {
        cp.rect = v.content_box;
        cp.radii = compute_inner_radii(
            v.style.border_radius, v.border_box.width, v.border_box.height,
            GravityEdgeSizes{v.border.top + v.padding.top, v.border.right + v.padding.right,
                             v.border.bottom + v.padding.bottom, v.border.left + v.padding.left});
    } else if (rbox == kClipPathMarginBoxArea) {
        cp.rect = GravityRect{
            v.border_box.x - v.margin.left,
            v.border_box.y - v.margin.top,
            std::max(0.0F, v.border_box.width + v.margin.left + v.margin.right),
            std::max(0.0F, v.border_box.height + v.margin.top + v.margin.bottom)};
        const GravityCssCornerRadii used_br =
            clamp_corner_radii_for_box(v.style.border_radius, v.border_box.width, v.border_box.height);
        cp.radii = expand_corner_radii_outward(used_br, v.margin);
    } else {
        cp.rect = v.border_box;
        cp.radii = clamp_corner_radii_for_box(v.style.border_radius, v.border_box.width, v.border_box.height);
    }
    cp.clip_path = cp_spec;
    cp.dom_node = v.dom_node;
    return cp;
}

GravityCssColor compute_average_image_color(const StoredNodeImage& img) noexcept {
    const size_t px_count = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    if (px_count == 0U || img.rgba.size() < px_count * kRgbaChannelCount) {
        return GravityCssColor{0U, 0U, 0U, 0U};
    }
    constexpr double kChannelMaxD = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr double kAlphaEpsD = 1.0e-9;
    double sum_r = 0.0;
    double sum_g = 0.0;
    double sum_b = 0.0;
    double sum_a = 0.0;
    const uint8_t* p = img.rgba.data();
    for (size_t i = 0U; i < px_count; ++i) {
        const size_t base = i * kRgbaChannelCount;
        const double a = static_cast<double>(p[base + kRgbaAlphaOffset]) / kChannelMaxD;
        sum_r += static_cast<double>(p[base + kRgbaRedOffset]) * a;
        sum_g += static_cast<double>(p[base + kRgbaGreenOffset]) * a;
        sum_b += static_cast<double>(p[base + kRgbaBlueOffset]) * a;
        sum_a += a;
    }
    const double avg_a = sum_a / static_cast<double>(px_count);
    if (avg_a <= kAlphaEpsD) return GravityCssColor{0U, 0U, 0U, 0U};
    auto to_u8 = [](double val) noexcept -> uint8_t {
        constexpr double kMaxCh = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
        const double c = std::clamp(std::round(val), 0.0, kMaxCh);
        return static_cast<uint8_t>(c);
    };
    return GravityCssColor{
        to_u8(sum_r / sum_a),
        to_u8(sum_g / sum_a),
        to_u8(sum_b / sum_a),
        to_u8(avg_a * kChannelMaxD)};
}

void emit_border_area_push_clip(const GravityLayoutBoxView& v,
                                std::vector<GravityPaintCommand>& out_cmds) {
    GravityPaintCommand cl{};
    cl.kind = GRAVITY_PAINT_PUSH_CLIP;
    cl.rect = v.border_box;
    cl.radii = v.style.border_radius;
    cl.border_widths = v.border;
    for (size_t e = 0U; e < 4U; ++e) cl.border_styles[e] = v.style.border_style[e];
    cl.bg_clip = GRAVITY_BOX_AREA_STROKE_BOX;
    cl.dom_node = v.dom_node;
    out_cmds.push_back(cl);
}

void emit_background_url_image_layer(const StoredNodeImage& bg_img,
                                     const GravityCssBackgroundLayer* bl,
                                     const GravityRect& img_clip_rect,
                                     const GravityCssCornerRadii& img_clip_radii,
                                     const GravityRect& img_origin,
                                     bool img_border_area,
                                     const GravityLayoutBoxView& v_border_src,
                                     std::vector<GravityPaintCommand>& out_cmds) {
    if (img_clip_rect.width <= 0.0F || img_clip_rect.height <= 0.0F) return;
    float nat_w = static_cast<float>(bg_img.width);
    float nat_h = static_cast<float>(bg_img.height);
    /* CSS Images 4 §2.2: apply image-set() resolution density scaling when size_kind == AUTO. */
    if (bl != nullptr && bl->size_kind == GRAVITY_BG_SIZE_AUTO && bl->size_w_px > 0.0F) {
        nat_w /= bl->size_w_px;
        nat_h /= bl->size_w_px;
    }
    const float nat_ratio = nat_w / std::max(kBgRatioDimEps, nat_h);
    float draw_w = nat_w;
    float draw_h = nat_h;
    bool w_was_auto = true;
    bool h_was_auto = true;
    bool visible = true;
    if (bl != nullptr && bl->size_kind != GRAVITY_BG_SIZE_AUTO) {
        if (bl->size_kind == GRAVITY_BG_SIZE_CONTAIN || bl->size_kind == GRAVITY_BG_SIZE_COVER) {
            const float sx = img_origin.width / nat_w;
            const float sy = img_origin.height / nat_h;
            const float s = (bl->size_kind == GRAVITY_BG_SIZE_CONTAIN) ? std::min(sx, sy) : std::max(sx, sy);
            draw_w = std::max(0.0F, nat_w * s);
            draw_h = std::max(0.0F, nat_h * s);
            w_was_auto = false;
            h_was_auto = false;
        } else if (bl->size_kind == GRAVITY_BG_SIZE_EXPLICIT) {
            auto eval_bg_dim = [](GravityCssLength len, float basis, bool& is_auto) noexcept {
                if (len.unit == GRAVITY_LEN_PX) { is_auto = false; return std::max(0.0F, len.value); }
                if (len.unit == GRAVITY_LEN_PERCENT) { is_auto = false; return std::max(0.0F, (len.value / kBgPctDivisor) * basis); }
                if (len.unit == GRAVITY_LEN_CALC) { is_auto = false; return std::max(0.0F, len.value + (len.percent / kBgPctDivisor) * basis); }
                is_auto = true;
                return 0.0F;
            };
            const float rw = eval_bg_dim(bl->size_w, img_origin.width, w_was_auto);
            const float rh = eval_bg_dim(bl->size_h, img_origin.height, h_was_auto);
            if ((!w_was_auto && rw <= 0.0F) || (!h_was_auto && rh <= 0.0F)) {
                visible = false;
            } else if (!w_was_auto && !h_was_auto) {
                draw_w = rw;
                draw_h = rh;
            } else if (!w_was_auto && h_was_auto) {
                draw_w = rw;
                draw_h = rw / nat_ratio;
            } else if (w_was_auto && !h_was_auto) {
                draw_h = rh;
                draw_w = rh * nat_ratio;
            }
        }
    }
    GravityCssBgRepeatAxis rx{}, ry{};
    resolve_bg_repeat_axes(bl, rx, ry);
    /* CSS Backgrounds 3 §3.4 & §3.9: round tile sizing with auto-axis aspect ratio preservation. */
    if (visible && draw_w > 0.0F && draw_h > 0.0F) {
        const bool round_x = (rx == GRAVITY_BG_REPEAT_AXIS_ROUND && img_origin.width > 0.0F);
        const bool round_y = (ry == GRAVITY_BG_REPEAT_AXIS_ROUND && img_origin.height > 0.0F);
        if (round_x && round_y) {
            draw_w = img_origin.width / std::max(1.0F, std::round(img_origin.width / draw_w));
            draw_h = img_origin.height / std::max(1.0F, std::round(img_origin.height / draw_h));
        } else if (round_x) {
            const float new_w = img_origin.width / std::max(1.0F, std::round(img_origin.width / draw_w));
            if (h_was_auto) draw_h = new_w / nat_ratio;
            draw_w = new_w;
        } else if (round_y) {
            const float new_h = img_origin.height / std::max(1.0F, std::round(img_origin.height / draw_h));
            if (w_was_auto) draw_w = new_h * nat_ratio;
            draw_h = new_h;
        }
    }
    if (!visible || draw_w <= 0.0F || draw_h <= 0.0F) return;

    auto eval_bg_pos = [](const GravityCssLength& l,
                          float pct_fallback,
                          float px_fallback,
                          bool is_px_fallback,
                          float avail_delta) noexcept -> float {
        if (l.unit == GRAVITY_LEN_PERCENT) return (l.value / kBgPctDivisor) * avail_delta;
        if (l.unit == GRAVITY_LEN_PX) return l.value;
        if (l.unit == GRAVITY_LEN_CALC) return l.value + (l.percent / kBgPctDivisor) * avail_delta;
        return is_px_fallback ? px_fallback : (pct_fallback / kBgPctDivisor) * avail_delta;
    };
    float ox = img_origin.x +
               ((bl != nullptr)
                    ? eval_bg_pos(bl->pos_x, bl->pos_x_pct, bl->pos_x_px,
                                  bl->pos_x_is_px, img_origin.width - draw_w)
                    : 0.0F);
    float oy = img_origin.y +
               ((bl != nullptr)
                    ? eval_bg_pos(bl->pos_y, bl->pos_y_pct, bl->pos_y_px,
                                  bl->pos_y_is_px, img_origin.height - draw_h)
                    : 0.0F);

    float stride_x = draw_w;
    float stride_y = draw_h;
    bool rep_x = (rx == GRAVITY_BG_REPEAT_AXIS_REPEAT || rx == GRAVITY_BG_REPEAT_AXIS_ROUND);
    bool rep_y = (ry == GRAVITY_BG_REPEAT_AXIS_REPEAT || ry == GRAVITY_BG_REPEAT_AXIS_ROUND);
    if (rx == GRAVITY_BG_REPEAT_AXIS_SPACE) {
        const float nx = std::floor(img_origin.width / draw_w);
        if (nx >= 2.0F) {
            stride_x = draw_w + (img_origin.width - nx * draw_w) / (nx - 1.0F);
            ox = img_origin.x;
            rep_x = true;
        } else if (nx < 1.0F) {
            ox = img_origin.x;
            rep_x = false;
        } else {
            rep_x = false;
        }
    }
    if (ry == GRAVITY_BG_REPEAT_AXIS_SPACE) {
        const float ny = std::floor(img_origin.height / draw_h);
        if (ny >= 2.0F) {
            stride_y = draw_h + (img_origin.height - ny * draw_h) / (ny - 1.0F);
            oy = img_origin.y;
            rep_y = true;
        } else if (ny < 1.0F) {
            oy = img_origin.y;
            rep_y = false;
        } else {
            rep_y = false;
        }
    }

    if (img_border_area) emit_border_area_push_clip(v_border_src, out_cmds);

    /* CSS Backgrounds 3 §3.4: sub-pixel / dense periodic tiling integrates over a pixel to
       the exact premultiplied area-average color of the tile (avoids tile-budget truncation). */
    const double est_cols = rep_x
                                ? (static_cast<double>(img_clip_rect.width) /
                                       std::max(static_cast<double>(stride_x), kMinTileStridePxD) +
                                   kTileGridMarginTiles)
                                : 1.0;
    const double est_rows = rep_y
                                ? (static_cast<double>(img_clip_rect.height) /
                                       std::max(static_cast<double>(stride_y), kMinTileStridePxD) +
                                   kTileGridMarginTiles)
                                : 1.0;
    const bool subpixel_dense_repeat =
        rep_x && rep_y &&
        (draw_w < kBgNearZeroTileMinPx || draw_h < kBgNearZeroTileMinPx ||
         (est_cols * est_rows > static_cast<double>(kMaxBgTiles)));
    if (subpixel_dense_repeat) {
        const GravityCssColor avg = compute_average_image_color(bg_img);
        if (avg.a > 0U) {
            GravityPaintCommand fill{};
            fill.kind = GRAVITY_PAINT_FILL_RECT;
            fill.rect = img_clip_rect;
            fill.radii = img_clip_radii;
            fill.color = avg;
            fill.dom_node = v_border_src.dom_node;
            out_cmds.push_back(fill);
        }
        if (img_border_area) {
            GravityPaintCommand popb{};
            popb.kind = GRAVITY_PAINT_POP_CLIP;
            popb.dom_node = v_border_src.dom_node;
            out_cmds.push_back(popb);
        }
        return;
    }

    const bool has_clip_radii = has_any_corner_radius(img_clip_radii);
    const bool matches_clip_box =
        std::fabs(ox - img_clip_rect.x) <= kBgFitEpsPx &&
        std::fabs(oy - img_clip_rect.y) <= kBgFitEpsPx &&
        std::fabs(draw_w - img_clip_rect.width) <= kBgFitEpsPx &&
        std::fabs(draw_h - img_clip_rect.height) <= kBgFitEpsPx;
    const bool fits_single =
        !rep_x && !rep_y && !img_border_area &&
        (!has_clip_radii || matches_clip_box) &&
        ox >= img_clip_rect.x - kBgFitEpsPx && oy >= img_clip_rect.y - kBgFitEpsPx &&
        ox + draw_w <= img_clip_rect.x + img_clip_rect.width + kBgFitEpsPx &&
        oy + draw_h <= img_clip_rect.y + img_clip_rect.height + kBgFitEpsPx;
    if (fits_single) {
        GravityPaintCommand im{};
        im.kind = GRAVITY_PAINT_DRAW_IMAGE;
        im.rect = GravityRect{ox, oy, draw_w, draw_h};
        im.radii = has_clip_radii ? img_clip_radii : GravityCssCornerRadii{};
        im.image_rgba = bg_img.rgba.data();
        im.image_width = bg_img.width;
        im.image_height = bg_img.height;
        im.dom_node = v_border_src.dom_node;
        out_cmds.push_back(im);
    } else {
        GravityPaintCommand cl{};
        cl.kind = GRAVITY_PAINT_PUSH_CLIP;
        cl.rect = img_clip_rect;
        cl.radii = img_clip_radii;
        cl.dom_node = v_border_src.dom_node;
        out_cmds.push_back(cl);
        uint32_t tile_count = 0U;
        const float x_start = rep_x
                                  ? (ox - std::ceil((ox - img_clip_rect.x) / stride_x) * stride_x)
                                  : ox;
        const float y_start = rep_y
                                  ? (oy - std::ceil((oy - img_clip_rect.y) / stride_y) * stride_y)
                                  : oy;
        const float x_end = rep_x ? (img_clip_rect.x + img_clip_rect.width) : (ox + kBgFitEpsPx);
        const float y_end = rep_y ? (img_clip_rect.y + img_clip_rect.height) : (oy + kBgFitEpsPx);
        for (float ty = y_start; ty < y_end && tile_count < kMaxBgTiles; ty += stride_y) {
            for (float tx = x_start; tx < x_end && tile_count < kMaxBgTiles; tx += stride_x) {
                GravityPaintCommand im{};
                im.kind = GRAVITY_PAINT_DRAW_IMAGE;
                im.rect = GravityRect{tx, ty, draw_w, draw_h};
                im.image_rgba = bg_img.rgba.data();
                im.image_width = bg_img.width;
                im.image_height = bg_img.height;
                im.dom_node = v_border_src.dom_node;
                out_cmds.push_back(im);
                ++tile_count;
            }
        }
        GravityPaintCommand popc{};
        popc.kind = GRAVITY_PAINT_POP_CLIP;
        popc.dom_node = v_border_src.dom_node;
        out_cmds.push_back(popc);
    }
    if (img_border_area) {
        GravityPaintCommand popb{};
        popb.kind = GRAVITY_PAINT_POP_CLIP;
        popb.dom_node = v_border_src.dom_node;
        out_cmds.push_back(popb);
    }
}

struct BgTextMaskCtx {
    const GravityLayoutTree* layout = nullptr;
    GravityBoxId mask_root_box = GRAVITY_BOX_INVALID;
    GravityDisplayList* list = nullptr;
    GravityRect layer_rect{};
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
};

void emit_descendant_text_mask_commands(const GravityLayoutTree* layout,
                                        GravityBoxId root_box,
                                        GravityDisplayList* list,
                                        std::vector<GravityPaintCommand>& out_cmds);

void emit_text_clip_layer_begin(const BgTextMaskCtx& ctx,
                                std::vector<GravityPaintCommand>& out_cmds) {
    GravityPaintCommand push_tx{};
    push_tx.kind = GRAVITY_PAINT_PUSH_LAYER_FX;
    push_tx.rect = ctx.layer_rect;
    push_tx.bg_clip = GRAVITY_BOX_AREA_TEXT;
    push_tx.filter.brightness = kIdentityFilterValue;
    push_tx.filter.contrast = kIdentityFilterValue;
    push_tx.filter.opacity = kIdentityFilterValue;
    push_tx.dom_node = ctx.dom_node;
    out_cmds.push_back(push_tx);
}

void emit_text_clip_layer_end(const BgTextMaskCtx& ctx,
                              std::vector<GravityPaintCommand>& out_cmds) {
    GravityPaintCommand split{};
    split.kind = GRAVITY_PAINT_PUSH_CLIP;
    split.rect = ctx.layer_rect;
    split.bg_clip = GRAVITY_BOX_AREA_TEXT;
    split.dom_node = ctx.dom_node;
    out_cmds.push_back(split);
    emit_descendant_text_mask_commands(ctx.layout, ctx.mask_root_box, ctx.list, out_cmds);
    GravityPaintCommand pop_split{};
    pop_split.kind = GRAVITY_PAINT_POP_CLIP;
    pop_split.bg_clip = GRAVITY_BOX_AREA_TEXT;
    pop_split.dom_node = ctx.dom_node;
    out_cmds.push_back(pop_split);
    GravityPaintCommand pop_tx{};
    pop_tx.kind = GRAVITY_PAINT_POP_LAYER_FX;
    pop_tx.bg_clip = GRAVITY_BOX_AREA_TEXT;
    pop_tx.dom_node = ctx.dom_node;
    out_cmds.push_back(pop_tx);
}

void set_text_clip_layer_state(bool want_open,
                               const BgTextMaskCtx* text_mask_ctx,
                               bool& is_open,
                               std::vector<GravityPaintCommand>& out_cmds) {
    const bool target_open = want_open && (text_mask_ctx != nullptr);
    if (target_open && !is_open) {
        emit_text_clip_layer_begin(*text_mask_ctx, out_cmds);
        is_open = true;
    } else if (!target_open && is_open && text_mask_ctx != nullptr) {
        emit_text_clip_layer_end(*text_mask_ctx, out_cmds);
        is_open = false;
    }
}

void emit_box_background_commands(const GravityRect& paint_rect,
                                  const GravityCssCornerRadii& radii,
                                  const GravityLayoutBoxView& v,
                                  const GravityComputedStyleExt* ext,
                                  std::vector<GravityPaintCommand>& out_cmds,
                                  const GravityRect* color_rect_override = nullptr,
                                  const GravityRect* grad_origin_override = nullptr,
                                  bool allow_per_layer_boxes = false,
                                  const BgTextMaskCtx* text_mask_ctx = nullptr,
                                  bool* io_text_clip_open = nullptr) {
    bool local_text_clip_open = false;
    bool& text_clip_open = (io_text_clip_open != nullptr) ? *io_text_clip_open : local_text_clip_open;
    constexpr float kBgPctDiv = kBgPctDivisor;
    auto eval_bg_dim_grad = [](GravityCssLength len, float basis, bool& is_auto) noexcept -> float {
        if (len.unit == GRAVITY_LEN_PX) { is_auto = false; return std::max(0.0F, len.value); }
        if (len.unit == GRAVITY_LEN_PERCENT) { is_auto = false; return std::max(0.0F, (len.value / kBgPctDiv) * basis); }
        if (len.unit == GRAVITY_LEN_CALC) { is_auto = false; return std::max(0.0F, len.value + (len.percent / kBgPctDiv) * basis); }
        is_auto = true;
        return basis;
    };
    auto eval_bg_pos_axis = [](const GravityCssLength& l,
                               float pct_fb,
                               float px_fb,
                               bool is_px_fb,
                               float avail_delta) noexcept -> float {
        if (l.unit == GRAVITY_LEN_PERCENT) return (l.value / kBgPctDiv) * avail_delta;
        if (l.unit == GRAVITY_LEN_PX) return l.value;
        if (l.unit == GRAVITY_LEN_CALC) return l.value + (l.percent / kBgPctDiv) * avail_delta;
        return is_px_fb ? px_fb : (pct_fb / kBgPctDiv) * avail_delta;
    };

    if (v.style.background_color.a > 0U) {
        /* CSS Backgrounds 3 §3.7: background-color clips to the bottom-most background layer's clip area. */
        GravityCssBoxArea color_clip_area =
            (ext != nullptr) ? box_area_from_legacy_clip(ext->background_clip) : GRAVITY_BOX_AREA_BORDER_BOX;
        if (ext != nullptr && ext->extra_bg_layer_count > 0U) {
            const GravityCssBackgroundLayer& bot = ext->bg_layers[ext->extra_bg_layer_count - 1U];
            if (bot.has_clip) color_clip_area = bot.clip;
        }
        set_text_clip_layer_state(color_clip_area == GRAVITY_BOX_AREA_TEXT, text_mask_ctx, text_clip_open, out_cmds);
        const bool color_border_area = allow_per_layer_boxes && (color_clip_area == GRAVITY_BOX_AREA_STROKE_BOX);
        GravityRect col_rect = (color_rect_override != nullptr) ? *color_rect_override : paint_rect;
        GravityCssCornerRadii col_radii = radii;
        if (allow_per_layer_boxes && color_rect_override == nullptr &&
            ext != nullptr && ext->extra_bg_layer_count > 1U &&
            color_clip_area != GRAVITY_BOX_AREA_TEXT && color_clip_area != GRAVITY_BOX_AREA_STROKE_BOX) {
            col_rect = compute_box_area_rect(v, color_clip_area);
            col_radii = compute_box_area_radii(v, color_clip_area);
        }
        if (color_border_area) emit_border_area_push_clip(v, out_cmds);
        GravityPaintCommand bg{};
        bg.kind = GRAVITY_PAINT_FILL_RECT;
        bg.rect = col_rect;
        bg.radii = col_radii;
        bg.color = v.style.background_color;
        bg.dom_node = v.dom_node;
        out_cmds.push_back(bg);
        if (color_border_area) {
            GravityPaintCommand popc{};
            popc.kind = GRAVITY_PAINT_POP_CLIP;
            popc.dom_node = v.dom_node;
            out_cmds.push_back(popc);
        }
    }

    const GravityRect default_origin = (grad_origin_override != nullptr) ? *grad_origin_override : paint_rect;
    if (ext != nullptr && ext->extra_bg_layer_count > 0U) {
        for (size_t li = ext->extra_bg_layer_count; li > 0U; --li) {
            const GravityCssBackgroundLayer& l = ext->bg_layers[li - 1U];
            if (!l.active || !l.gradient.has_gradient || l.gradient.stop_count < 1U) continue;
            const GravityCssBoxArea c_area =
                l.has_clip ? l.clip : box_area_from_legacy_clip(ext->background_clip);
            GravityRect layer_clip_r = paint_rect;
            GravityCssCornerRadii layer_clip_radii = radii;
            GravityRect layer_origin_r = default_origin;
            bool layer_border_area = false;
            if (allow_per_layer_boxes) {
                layer_border_area = (c_area == GRAVITY_BOX_AREA_STROKE_BOX);
                if (c_area != GRAVITY_BOX_AREA_TEXT && c_area != GRAVITY_BOX_AREA_STROKE_BOX) {
                    layer_clip_r = compute_box_area_rect(v, c_area);
                    layer_clip_radii = compute_box_area_radii(v, c_area);
                }
                const GravityCssBoxArea o_area =
                    l.has_origin ? l.origin
                                 : (ext->has_background_origin ? ext->background_origin : GRAVITY_BOX_AREA_PADDING_BOX);
                layer_origin_r = compute_box_area_rect(v, o_area);
            }
            if (layer_clip_r.width <= 0.0F || layer_clip_r.height <= 0.0F) continue;

            float tw = layer_origin_r.width;
            float th = layer_origin_r.height;
            bool visible = true;
            if (l.size_kind == GRAVITY_BG_SIZE_EXPLICIT) {
                bool w_auto = true, h_auto = true;
                const float rw = eval_bg_dim_grad(l.size_w, layer_origin_r.width, w_auto);
                const float rh = eval_bg_dim_grad(l.size_h, layer_origin_r.height, h_auto);
                if ((!w_auto && rw <= 0.0F) || (!h_auto && rh <= 0.0F)) {
                    visible = false;
                } else {
                    tw = w_auto ? layer_origin_r.width : rw;
                    th = h_auto ? layer_origin_r.height : rh;
                }
            }
            if (!visible || tw <= 0.0F || th <= 0.0F) continue;

            GravityCssBgRepeatAxis rx{}, ry{};
            resolve_bg_repeat_axes(&l, rx, ry);
            if (rx == GRAVITY_BG_REPEAT_AXIS_ROUND && layer_origin_r.width > 0.0F && tw > 0.0F) {
                const float nx = std::max(1.0F, std::round(layer_origin_r.width / tw));
                tw = layer_origin_r.width / nx;
            }
            if (ry == GRAVITY_BG_REPEAT_AXIS_ROUND && layer_origin_r.height > 0.0F && th > 0.0F) {
                const float ny = std::max(1.0F, std::round(layer_origin_r.height / th));
                th = layer_origin_r.height / ny;
            }

            float base_tx = layer_origin_r.x + eval_bg_pos_axis(l.pos_x, l.pos_x_pct, l.pos_x_px,
                                                                l.pos_x_is_px, layer_origin_r.width - tw);
            float base_ty = layer_origin_r.y + eval_bg_pos_axis(l.pos_y, l.pos_y_pct, l.pos_y_px,
                                                                l.pos_y_is_px, layer_origin_r.height - th);
            if (rx == GRAVITY_BG_REPEAT_AXIS_SPACE && layer_origin_r.width > 0.0F && tw <= layer_origin_r.width) {
                const float nx = std::floor(layer_origin_r.width / tw);
                if (nx >= 2.0F) base_tx = layer_origin_r.x;
            }
            if (ry == GRAVITY_BG_REPEAT_AXIS_SPACE && layer_origin_r.height > 0.0F && th <= layer_origin_r.height) {
                const float ny = std::floor(layer_origin_r.height / th);
                if (ny >= 2.0F) base_ty = layer_origin_r.y;
            }

            set_text_clip_layer_state(c_area == GRAVITY_BOX_AREA_TEXT, text_mask_ctx, text_clip_open, out_cmds);
            if (layer_border_area) emit_border_area_push_clip(v, out_cmds);
            GravityPaintCommand gr{};
            gr.kind = gradient_op_for_kind(l.grad_kind);
            gr.rect = layer_clip_r;
            gr.radii = layer_clip_radii;
            gr.gradient = l.gradient;
            gr.gradient_repeating = l.grad_repeating;
            gr.gradient_cx_pct = l.grad_cx_pct;
            gr.gradient_cy_pct = l.grad_cy_pct;
            gr.bg_pos_x_px = base_tx - layer_clip_r.x;
            gr.bg_pos_y_px = base_ty - layer_clip_r.y;
            gr.bg_pos_x_is_px = true;
            gr.bg_pos_y_is_px = true;
            /* Pack origin box size in bg_pos_*_pct when SPACE needs spacing stride inside rasterizer. */
            gr.bg_pos_x_pct = layer_origin_r.width;
            gr.bg_pos_y_pct = layer_origin_r.height;
            gr.bg_size_w_px = tw;
            gr.bg_size_h_px = th;
            gr.bg_size_kind = GRAVITY_BG_SIZE_EXPLICIT;
            gr.bg_repeat = l.repeat;
            gr.bg_repeat_x = rx;
            gr.bg_repeat_y = ry;
            gr.dom_node = v.dom_node;
            out_cmds.push_back(gr);
            if (layer_border_area) {
                GravityPaintCommand popc{};
                popc.kind = GRAVITY_PAINT_POP_CLIP;
                popc.dom_node = v.dom_node;
                out_cmds.push_back(popc);
            }
        }
    } else if (v.style.background_gradient.has_gradient && v.style.background_gradient.stop_count >= 1U) {
        const GravityCssBoxArea single_clip =
            (ext != nullptr) ? box_area_from_legacy_clip(ext->background_clip) : GRAVITY_BOX_AREA_BORDER_BOX;
        set_text_clip_layer_state(single_clip == GRAVITY_BOX_AREA_TEXT, text_mask_ctx, text_clip_open, out_cmds);
        GravityPaintCommand gr{};
        gr.kind = gradient_op_for_kind(ext != nullptr ? ext->gradient_kind : GRAVITY_GRADIENT_LINEAR);
        gr.rect = paint_rect;
        gr.radii = radii;
        gr.gradient = v.style.background_gradient;
        gr.gradient_repeating = (ext != nullptr) ? ext->gradient_repeating : false;
        gr.gradient_cx_pct = (ext != nullptr) ? ext->gradient_cx_pct : kPaintDefaultGradCenterPct;
        gr.gradient_cy_pct = (ext != nullptr) ? ext->gradient_cy_pct : kPaintDefaultGradCenterPct;
        gr.bg_repeat = GRAVITY_BG_REPEAT;
        gr.bg_repeat_x = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        gr.bg_repeat_y = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        if (grad_origin_override != nullptr &&
            grad_origin_override->width > 0.0F && grad_origin_override->height > 0.0F &&
            (std::fabs(grad_origin_override->x - paint_rect.x) > kBgFitEpsPx ||
             std::fabs(grad_origin_override->y - paint_rect.y) > kBgFitEpsPx ||
             std::fabs(grad_origin_override->width - paint_rect.width) > kBgFitEpsPx ||
             std::fabs(grad_origin_override->height - paint_rect.height) > kBgFitEpsPx)) {
            gr.bg_pos_x_px = grad_origin_override->x - paint_rect.x;
            gr.bg_pos_y_px = grad_origin_override->y - paint_rect.y;
            gr.bg_pos_x_is_px = true;
            gr.bg_pos_y_is_px = true;
            gr.bg_size_w_px = grad_origin_override->width;
            gr.bg_size_h_px = grad_origin_override->height;
            gr.bg_size_kind = GRAVITY_BG_SIZE_EXPLICIT;
        } else {
            gr.bg_size_kind = GRAVITY_BG_SIZE_AUTO;
        }
        gr.dom_node = v.dom_node;
        out_cmds.push_back(gr);
    }

    if (io_text_clip_open == nullptr && text_clip_open) {
        set_text_clip_layer_state(false, text_mask_ctx, text_clip_open, out_cmds);
    }
}

bool is_replaced_content_box(const GravityLayoutBoxView& v, const GravityDisplayList* list) noexcept {
    if (v.dom_node == GRAVITY_NODE_INVALID || list == nullptr) return false;
    return find_node_image(list, v.dom_node, GRAVITY_NODE_IMAGE_CONTENT) != nullptr ||
           find_node_image(list, v.dom_node, GRAVITY_NODE_IMAGE_CONTENT_BAKED_TRANSFORM) != nullptr;
}

/* CSS Overflow 3 §3.1 & CSS Contain 2 §3.4: propagate first body child's overflow to viewport
   when root html has overflow: visible in both axes and neither html nor body has paint/layout containment. */
GravityBoxId detect_propagated_overflow_box(const GravityLayoutTree* layout,
                                            GravityBoxId root_box,
                                            const GravityDisplayList* list) noexcept {
    if (layout == nullptr || root_box == GRAVITY_BOX_INVALID) return GRAVITY_BOX_INVALID;
    GravityLayoutBoxView root_v{};
    if (!gravity_layout_get_box(layout, root_box, &root_v)) return GRAVITY_BOX_INVALID;
    if (is_replaced_content_box(root_v, list)) return GRAVITY_BOX_INVALID;
    if (root_v.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
        root_v.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) {
        return GRAVITY_BOX_INVALID;
    }
    const GravityComputedStyleExt* root_ext = gravity_layout_box_style_ext(layout, root_box);
    if (root_ext != nullptr && (root_ext->contain_flags & kContainBlocksViewportProp) != 0U) {
        return GRAVITY_BOX_INVALID;
    }
    for (GravityBoxId ch = root_v.first_child; ch != GRAVITY_BOX_INVALID;) {
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, ch, &cv)) break;
        if (cv.dom_node != GRAVITY_NODE_INVALID && cv.kind != GRAVITY_BOX_TEXT &&
            cv.kind != GRAVITY_BOX_ANONYMOUS_BLOCK) {
            if (is_replaced_content_box(cv, list)) return GRAVITY_BOX_INVALID;
            const GravityComputedStyleExt* cext = gravity_layout_box_style_ext(layout, ch);
            if (cext != nullptr && (cext->contain_flags & kContainBlocksViewportProp) != 0U) {
                return GRAVITY_BOX_INVALID;
            }
            if (cv.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                cv.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) {
                return ch;
            }
            return GRAVITY_BOX_INVALID;
        }
        ch = cv.next_sibling;
    }
    return GRAVITY_BOX_INVALID;
}

void emit_propagated_canvas_background(const GravityLayoutTree* layout,
                                       GravityBoxId root_box,
                                       GravityDisplayList* list) {
    float vw = 0.0F;
    float vh = 0.0F;
    if (!gravity_layout_viewport_size(layout, &vw, &vh) || vw <= 0.0F || vh <= 0.0F) {
        return;
    }
    GravityLayoutBoxView root_v{};
    if (!gravity_layout_get_box(layout, root_box, &root_v)) return;
    const GravityComputedStyleExt* root_ext = gravity_layout_box_style_ext(layout, root_box);
    const GravityRect canvas_rect{0.0F, 0.0F, vw, vh};
    const GravityCssCornerRadii no_radii{};
    /* CSS Backgrounds 3 §2.11.2 & Containment 2 §3.2: paint/layout containment blocks propagation;
       background-clip: text/border-area on root or propagated body still paints the full canvas. */
    const bool root_blocks_body_prop =
        (root_ext != nullptr && (root_ext->contain_flags & kContainBlocksViewportProp) != 0U);

    auto emit_canvas_bg_from_source = [&](GravityBoxId src_box,
                                          const GravityLayoutBoxView& src_v,
                                          const GravityComputedStyleExt* src_ext) {
        list->propagated_bg_box = src_box;
        /* CSS Masking 1 §5.1 / Compositing 1 §3.1: root element clip-path clips the canvas background. */
        const bool clip_root_bg =
            (root_ext != nullptr && root_ext->clip_path.kind != GRAVITY_CLIP_PATH_NONE);
        if (clip_root_bg) {
            list->commands.push_back(make_clip_path_command(root_v, root_ext->clip_path));
        }
        /* CSS Backgrounds 3 §2.11.2: canvas background positioning area is the root element's
           background-origin box (falling back to viewport if root box is empty). When root uses
           scrollbar-gutter: stable both-edges with zero left margin, align to gutter-adjusted canvas x=0. */
        const GravityCssBoxArea default_orig =
            (src_ext != nullptr && src_ext->has_background_origin)
                ? src_ext->background_origin
                : GRAVITY_BOX_AREA_PADDING_BOX;
        auto resolve_root_origin = [&](GravityCssBoxArea area) noexcept -> GravityRect {
            GravityRect r = compute_box_area_rect(root_v, area);
            if (r.width <= 0.0F || r.height <= 0.0F) return canvas_rect;
            if (root_ext != nullptr &&
                root_ext->scrollbar_gutter == static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH) &&
                root_v.style.position == GRAVITY_POSITION_STATIC &&
                std::fabs(root_v.margin.left) <= kBgFitEpsPx &&
                r.x > 0.0F && std::fabs(r.width - vw) <= kBgFitEpsPx) {
                r.x = 0.0F;
            }
            return r;
        };
        const GravityRect root_orig = resolve_root_origin(default_orig);
        emit_box_background_commands(canvas_rect, no_radii, src_v, src_ext, list->commands,
                                     nullptr, &root_orig, false);
        if (const StoredNodeImage* bg_img = find_box_bg_url_image(src_v, src_ext, list)) {
            const GravityCssBackgroundLayer* bl = nullptr;
            if (src_ext != nullptr && src_ext->extra_bg_layer_count > 0U) {
                for (uint8_t li = 0U; li < src_ext->extra_bg_layer_count; ++li) {
                    if (src_ext->bg_layers[li].active && !src_ext->bg_layers[li].gradient.has_gradient) {
                        bl = &src_ext->bg_layers[li];
                        break;
                    }
                }
                if (bl == nullptr) bl = &src_ext->bg_layers[0];
            }
            const GravityCssBoxArea img_orig_area =
                (bl != nullptr && bl->has_origin) ? bl->origin : default_orig;
            const GravityRect img_orig = resolve_root_origin(img_orig_area);
            emit_background_url_image_layer(*bg_img, bl, canvas_rect, no_radii, img_orig,
                                            false, root_v, list->commands);
        }
        if (clip_root_bg) {
            GravityPaintCommand pop_cp{};
            pop_cp.kind = GRAVITY_PAINT_POP_CLIP_PATH;
            pop_cp.dom_node = root_v.dom_node;
            list->commands.push_back(pop_cp);
        }
    };

    if (box_has_canvas_background(root_v, root_ext, list)) {
        emit_canvas_bg_from_source(root_box, root_v, root_ext);
        return;
    }
    if (root_blocks_body_prop) return;
    for (GravityBoxId ch = root_v.first_child; ch != GRAVITY_BOX_INVALID;) {
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, ch, &cv)) break;
        if (cv.dom_node != GRAVITY_NODE_INVALID && cv.kind != GRAVITY_BOX_TEXT &&
            cv.kind != GRAVITY_BOX_ANONYMOUS_BLOCK) {
            const GravityComputedStyleExt* cext = gravity_layout_box_style_ext(layout, ch);
            const bool body_blocks =
                (cext != nullptr && (cext->contain_flags & kContainBlocksViewportProp) != 0U);
            if (!body_blocks && box_has_canvas_background(cv, cext, list)) {
                emit_canvas_bg_from_source(ch, cv, cext);
            }
            break;
        }
        ch = cv.next_sibling;
    }
}

GravityRect compute_table_grid_border_box(const GravityLayoutTree* layout,
                                         const GravityLayoutBoxView& v,
                                         bool* out_has_captions) noexcept {
    if (out_has_captions != nullptr) *out_has_captions = false;
    if (v.kind != GRAVITY_BOX_TABLE) return v.border_box;
    float top_cap_h = 0.0F;
    float bot_cap_h = 0.0F;
    bool any_cap = false;
    for (GravityBoxId ch = v.first_child; ch != GRAVITY_BOX_INVALID;) {
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, ch, &cv)) break;
        if (cv.style.display == GRAVITY_DISPLAY_TABLE_CAPTION) {
            any_cap = true;
            const GravityComputedStyleExt* cext = gravity_layout_box_style_ext(layout, ch);
            const float cap_h = cv.border_box.height + cv.margin.top + cv.margin.bottom;
            if (cext != nullptr && cext->caption_side_bottom) {
                bot_cap_h += cap_h;
            } else {
                top_cap_h += cap_h;
            }
        }
        ch = cv.next_sibling;
    }
    if (out_has_captions != nullptr) *out_has_captions = any_cap;
    if (!any_cap) return v.border_box;
    return GravityRect{v.border_box.x, v.border_box.y + top_cap_h, v.border_box.width,
                       std::max(0.0F, v.border_box.height - top_cap_h - bot_cap_h)};
}

GravityLayoutBoxView effective_self_paint_view(const GravityLayoutTree* layout,
                                               const GravityLayoutBoxView& v,
                                               bool* out_has_captions) noexcept {
    bool any_cap = false;
    const GravityRect gbb = compute_table_grid_border_box(layout, v, &any_cap);
    if (out_has_captions != nullptr) *out_has_captions = any_cap;
    if (!any_cap) return v;
    GravityLayoutBoxView gv = v;
    gv.border_box = gbb;
    gv.content_box.y = gbb.y + v.border.top + v.padding.top;
    gv.content_box.height =
        std::max(0.0F, gbb.height - v.border.top - v.border.bottom - v.padding.top - v.padding.bottom);
    return gv;
}

bool is_table_internal_layer_display(const GravityLayoutBoxView& v) noexcept {
    const GravityCssDisplay d = v.style.display;
    return d == GRAVITY_DISPLAY_TABLE_COLUMN || d == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP ||
           d == GRAVITY_DISPLAY_TABLE_ROW || d == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
           d == GRAVITY_DISPLAY_TABLE_HEADER_GROUP || d == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP;
}

bool box_has_any_background(const GravityLayoutBoxView& v, const GravityComputedStyleExt* ext) noexcept {
    if (v.style.background_color.a > 0U) return true;
    if (ext != nullptr && ext->extra_bg_layer_count > 0U) {
        for (size_t li = 0U; li < ext->extra_bg_layer_count; ++li) {
            const GravityCssBackgroundLayer& l = ext->bg_layers[li];
            if (l.active && l.gradient.has_gradient && l.gradient.stop_count >= 1U) return true;
        }
    } else if (v.style.background_gradient.has_gradient && v.style.background_gradient.stop_count >= 1U) {
        return true;
    }
    return false;
}

bool rects_overlap_axis(float a0, float a1, float b0, float b1) noexcept {
    constexpr float kOverlapEps = 0.25F;
    return (a1 > b0 + kOverlapEps) && (b1 > a0 + kOverlapEps);
}

void emit_cell_ancestor_table_backgrounds(const GravityLayoutTree* layout,
                                          GravityBoxId cell_box_id,
                                          const GravityLayoutBoxView& cell_v,
                                          const GravityRect& cell_bg_rect,
                                          const GravityCssCornerRadii& cell_radii,
                                          GravityDisplayList* list,
                                          std::vector<GravityPaintCommand>& out_cmds) {
    GravityBoxId tbl_id = GRAVITY_BOX_INVALID;
    GravityBoxId cur = cell_v.parent;
    constexpr size_t kMaxTableWalk = 4U;
    for (size_t step = 0U; step < kMaxTableWalk && cur != GRAVITY_BOX_INVALID; ++step) {
        GravityLayoutBoxView pv{};
        if (!gravity_layout_get_box(layout, cur, &pv)) break;
        if (pv.kind == GRAVITY_BOX_TABLE) {
            tbl_id = cur;
            break;
        }
        cur = pv.parent;
    }
    if (tbl_id == GRAVITY_BOX_INVALID) return;

    struct LayerPaint {
        GravityLayoutBoxView lv{};
        const GravityComputedStyleExt* lext = nullptr;
    };
    std::vector<LayerPaint> layers;

    GravityLayoutBoxView tv{};
    if (!gravity_layout_get_box(layout, tbl_id, &tv)) return;

    std::vector<LayerPaint> col_layers;
    std::vector<LayerPaint> rg_layers;
    std::vector<LayerPaint> row_layers;

    auto maybe_collect_col = [&](GravityBoxId cid, const GravityLayoutBoxView& cv) {
        if (cv.border_box.width <= 0.0F || cv.border_box.height <= 0.0F) return;
        if (!rects_overlap_axis(cv.border_box.x, cv.border_box.x + cv.border_box.width,
                                cell_v.border_box.x, cell_v.border_box.x + cell_v.border_box.width)) {
            return;
        }
        const GravityComputedStyleExt* cext = gravity_layout_box_style_ext(layout, cid);
        if (box_has_any_background(cv, cext)) col_layers.push_back(LayerPaint{cv, cext});
    };
    auto maybe_collect_row = [&](GravityBoxId rid, const GravityLayoutBoxView& rv) {
        if (rv.border_box.width <= 0.0F || rv.border_box.height <= 0.0F) return;
        if (!rects_overlap_axis(rv.border_box.y, rv.border_box.y + rv.border_box.height,
                                cell_v.border_box.y, cell_v.border_box.y + cell_v.border_box.height)) {
            return;
        }
        const GravityComputedStyleExt* rext = gravity_layout_box_style_ext(layout, rid);
        if (box_has_any_background(rv, rext)) row_layers.push_back(LayerPaint{rv, rext});
    };

    const bool separate_model = (cell_v.style.border_collapse != GRAVITY_BORDER_COLLAPSE_COLLAPSE);
    for (GravityBoxId ch = tv.first_child; ch != GRAVITY_BOX_INVALID;) {
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, ch, &cv)) break;
        if (cv.style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
            maybe_collect_col(ch, cv);
            for (GravityBoxId gc = cv.first_child; gc != GRAVITY_BOX_INVALID;) {
                GravityLayoutBoxView gcv{};
                if (!gravity_layout_get_box(layout, gc, &gcv)) break;
                if (gcv.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
                    maybe_collect_col(gc, gcv);
                }
                gc = gcv.next_sibling;
            }
        } else if (cv.style.display == GRAVITY_DISPLAY_TABLE_COLUMN) {
            maybe_collect_col(ch, cv);
        } else if (cv.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                   cv.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                   cv.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) {
            if (cv.border_box.width > 0.0F && cv.border_box.height > 0.0F &&
                rects_overlap_axis(cv.border_box.y, cv.border_box.y + cv.border_box.height,
                                   cell_v.border_box.y, cell_v.border_box.y + cell_v.border_box.height)) {
                const GravityComputedStyleExt* cext = gravity_layout_box_style_ext(layout, ch);
                if (box_has_any_background(cv, cext)) rg_layers.push_back(LayerPaint{cv, cext});
            }
            for (GravityBoxId rc = cv.first_child; rc != GRAVITY_BOX_INVALID;) {
                GravityLayoutBoxView rcv{};
                if (!gravity_layout_get_box(layout, rc, &rcv)) break;
                if (rcv.kind == GRAVITY_BOX_TABLE_ROW) maybe_collect_row(rc, rcv);
                rc = rcv.next_sibling;
            }
        } else if (cv.kind == GRAVITY_BOX_TABLE_ROW) {
            maybe_collect_row(ch, cv);
        }
        ch = cv.next_sibling;
    }
    (void)separate_model;

    layers.insert(layers.end(), col_layers.begin(), col_layers.end());
    layers.insert(layers.end(), rg_layers.begin(), rg_layers.end());
    layers.insert(layers.end(), row_layers.begin(), row_layers.end());
    if (layers.empty()) return;

    GravityPaintCommand cl{};
    cl.kind = GRAVITY_PAINT_PUSH_CLIP;
    cl.rect = cell_bg_rect;
    cl.radii = cell_radii;
    cl.dom_node = cell_v.dom_node;
    out_cmds.push_back(cl);
    const BgTextMaskCtx cell_text_mask{layout, cell_box_id, list, cell_bg_rect, cell_v.dom_node};
    for (const LayerPaint& lp : layers) {
        emit_box_background_commands(lp.lv.border_box, cell_radii, lp.lv, lp.lext, out_cmds, &cell_bg_rect,
                                     nullptr, false, &cell_text_mask, nullptr);
    }
    GravityPaintCommand popc{};
    popc.kind = GRAVITY_PAINT_POP_CLIP;
    out_cmds.push_back(popc);
}

bool has_collapsed_table_segs(const GravityLayoutTree* layout, GravityBoxId tbl_box) noexcept {
    const size_t n = gravity_layout_collapsed_border_count(layout);
    for (size_t i = 0U; i < n; ++i) {
        GravityCollapsedBorderSeg seg{};
        if (gravity_layout_collapsed_border_at(layout, i, &seg) && seg.table_box == tbl_box) {
            return true;
        }
    }
    return false;
}

void emit_collapsed_table_border_segs(const GravityLayoutTree* layout,
                                      GravityBoxId tbl_box,
                                      std::vector<GravityPaintCommand>& out_cmds) {
    GravityLayoutBoxView tv{};
    const bool has_tv = gravity_layout_get_box(layout, tbl_box, &tv);
    const float ox = has_tv ? tv.content_box.x : 0.0F;
    const float oy = has_tv ? tv.content_box.y : 0.0F;
    const size_t n = gravity_layout_collapsed_border_count(layout);
    for (size_t i = 0U; i < n; ++i) {
        GravityCollapsedBorderSeg seg{};
        if (!gravity_layout_collapsed_border_at(layout, i, &seg) || seg.table_box != tbl_box) continue;
        if (seg.style == GRAVITY_BORDER_NONE || seg.style == GRAVITY_BORDER_HIDDEN ||
            seg.color.a == 0U || seg.rect.width <= 0.0F || seg.rect.height <= 0.0F) {
            continue;
        }
        GravityPaintCommand cmd{};
        cmd.rect = seg.rect;
        cmd.rect.x += ox;
        cmd.rect.y += oy;
        if (seg.style == GRAVITY_BORDER_SOLID) {
            cmd.kind = GRAVITY_PAINT_FILL_RECT;
            cmd.color = seg.color;
        } else {
            cmd.kind = GRAVITY_PAINT_STROKE_BORDER;
            if (seg.is_vertical) {
                cmd.border_widths.left = seg.rect.width;
                cmd.border_styles[3] = seg.style;
                cmd.border_colors[3] = seg.color;
            } else {
                cmd.border_widths.top = seg.rect.height;
                cmd.border_styles[0] = seg.style;
                cmd.border_colors[0] = seg.color;
            }
        }
        out_cmds.push_back(cmd);
    }
}

GravityRect compute_collapsed_cell_bg_rect(const GravityLayoutTree* layout,
                                           const GravityLayoutBoxView& cell_v) noexcept {
    GravityRect r = cell_v.border_box;
    GravityBoxId cur = cell_v.parent;
    constexpr size_t kMaxWalk = 4U;
    constexpr float kEdgeEps = 0.5F;
    for (size_t s = 0U; s < kMaxWalk && cur != GRAVITY_BOX_INVALID; ++s) {
        GravityLayoutBoxView pv{};
        if (!gravity_layout_get_box(layout, cur, &pv)) break;
        if (pv.kind == GRAVITY_BOX_TABLE) {
            bool dummy = false;
            const GravityRect tgb = compute_table_grid_border_box(layout, pv, &dummy);
            const float gx0 = tgb.x + pv.border.left;
            const float gy0 = tgb.y + pv.border.top;
            const float gx1 = tgb.x + tgb.width - pv.border.right;
            const float gy1 = tgb.y + tgb.height - pv.border.bottom;
            const float x0 = r.x;
            const float y0 = r.y;
            const float x1 = r.x + r.width;
            const float y1 = r.y + r.height;
            const float ins_l = (std::fabs(x0 - gx0) <= kEdgeEps) ? std::max(cell_v.border.left, pv.border.left) : 0.0F;
            const float ins_t = (std::fabs(y0 - gy0) <= kEdgeEps) ? std::max(cell_v.border.top, pv.border.top) : 0.0F;
            const float ins_r = (std::fabs(x1 - gx1) <= kEdgeEps) ? std::max(cell_v.border.right, pv.border.right) : 0.0F;
            const float ins_b = (std::fabs(y1 - gy1) <= kEdgeEps) ? std::max(cell_v.border.bottom, pv.border.bottom) : 0.0F;
            return GravityRect{x0 + ins_l, y0 + ins_t, std::max(0.0F, r.width - ins_l - ins_r),
                               std::max(0.0F, r.height - ins_t - ins_b)};
        }
        cur = pv.parent;
    }
    return compute_padding_box(cell_v);
}

bool build_overflow_clip_command(const GravityLayoutTree* layout,
                                 GravityBoxId box_id,
                                 const GravityLayoutBoxView& v,
                                 const GravityComputedStyleExt* ext,
                                 const GravityDisplayList* list,
                                 bool box_is_transformed,
                                 GravityPaintCommand& out_cl) noexcept {
    if (list != nullptr && box_id == list->propagated_overflow_box) {
        return false;
    }
    const bool has_contain_paint =
        (ext != nullptr && (ext->contain_flags & kContainPaintFlag) != 0U);
    const bool ov_x_clips = (v.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE);
    const bool ov_y_clips = (v.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
    const bool synthetic_cell_clip =
        (v.kind == GRAVITY_BOX_TABLE_CELL && !ov_x_clips && !ov_y_clips && !has_contain_paint &&
         gravity_layout_box_has_synthetic_clip(layout, box_id));
    if (!has_contain_paint && !ov_x_clips && !ov_y_clips && !synthetic_cell_clip) {
        return false;
    }

    out_cl = GravityPaintCommand{};
    out_cl.kind = GRAVITY_PAINT_PUSH_CLIP;
    out_cl.dom_node = v.dom_node;

    if (v.parent == GRAVITY_BOX_INVALID && !has_contain_paint) {
        /* CSS Overflow 3 §3.1: root overflow clips the viewport, not root's local transformed space. */
        if (box_is_transformed) return false;
        float vw = 0.0F;
        float vh = 0.0F;
        if (gravity_layout_viewport_size(layout, &vw, &vh) && vw > 0.0F && vh > 0.0F) {
            out_cl.rect = GravityRect{0.0F, 0.0F, vw, vh};
        } else {
            out_cl.rect = compute_padding_box(v);
        }
        out_cl.radii = GravityCssCornerRadii{};
        return true;
    }

    if (synthetic_cell_clip) {
        out_cl.rect = v.content_box;
        out_cl.radii = compute_box_area_radii(v, GRAVITY_BOX_AREA_CONTENT_BOX);
        return true;
    }

    const bool clip_x = has_contain_paint || ov_x_clips;
    const bool clip_y = has_contain_paint || ov_y_clips;
    /* CSS Overflow 3 §4.1: overflow-clip-margin has no effect on scroll containers, even with contain: paint. */
    const bool is_scroll_container =
        v.style.overflow_x == GRAVITY_OVERFLOW_HIDDEN ||
        v.style.overflow_x == GRAVITY_OVERFLOW_SCROLL ||
        v.style.overflow_x == GRAVITY_OVERFLOW_AUTO ||
        v.style.overflow_y == GRAVITY_OVERFLOW_HIDDEN ||
        v.style.overflow_y == GRAVITY_OVERFLOW_SCROLL ||
        v.style.overflow_y == GRAVITY_OVERFLOW_AUTO;
    const bool allows_clip_margin =
        !is_scroll_container &&
        (has_contain_paint ||
         v.style.overflow_x == GRAVITY_OVERFLOW_CLIP ||
         v.style.overflow_y == GRAVITY_OVERFLOW_CLIP);

    GravityRect clip_rect = compute_padding_box(v);
    GravityCssCornerRadii clip_radii = compute_box_area_radii(v, GRAVITY_BOX_AREA_PADDING_BOX);

    /* CSS Overflow 3 §4.1: overflow-clip-margin expands the visual clip box for overflow: clip / contain: paint. */
    if (allows_clip_margin && ext != nullptr && ext->has_overflow_clip_margin) {
        const GravityCssBoxArea visual_box =
            (ext->overflow_clip_margin_box == GRAVITY_BOX_AREA_CONTENT_BOX ||
             ext->overflow_clip_margin_box == GRAVITY_BOX_AREA_BORDER_BOX)
                ? ext->overflow_clip_margin_box
                : GRAVITY_BOX_AREA_PADDING_BOX;
        clip_rect = compute_box_area_rect(v, visual_box);
        clip_radii = compute_box_area_radii(v, visual_box);
        const float margin_px =
            std::isfinite(ext->overflow_clip_margin_px) ? std::max(0.0F, ext->overflow_clip_margin_px) : 0.0F;
        if (margin_px > 0.0F) {
            clip_rect.x -= margin_px;
            clip_rect.y -= margin_px;
            clip_rect.width += kBothSidesMultiplier * margin_px;
            clip_rect.height += kBothSidesMultiplier * margin_px;
            const GravityEdgeSizes m_edges{margin_px, margin_px, margin_px, margin_px};
            clip_radii = expand_corner_radii_outward(clip_radii, m_edges);
        }
    }

    /* CSS Overflow 3 §3.1 & §3.3: single-axis clip leaves the visible axis unclipped and disables corner rounding. */
    if (clip_x && !clip_y) {
        clip_rect.y = -kClipUnboundedHalfExtentPx;
        clip_rect.height = kBothSidesMultiplier * kClipUnboundedHalfExtentPx;
        clip_radii = GravityCssCornerRadii{};
    } else if (!clip_x && clip_y) {
        clip_rect.x = -kClipUnboundedHalfExtentPx;
        clip_rect.width = kBothSidesMultiplier * kClipUnboundedHalfExtentPx;
        clip_radii = GravityCssCornerRadii{};
    }

    out_cl.rect = clip_rect;
    out_cl.radii = clip_radii;
    return true;
}

void emit_descendant_text_mask_commands(const GravityLayoutTree* layout,
                                        GravityBoxId root_box,
                                        GravityDisplayList* list,
                                        std::vector<GravityPaintCommand>& out_cmds) {
    /* CSS Backgrounds 4 §2.2: collect in-flow descendant text & text-decoration boxes to build
       the foreground clip mask. Fully opaque foreground glyphs/decorations completely occlude the
       background along the identical silhouette, so omitting them eliminates double-AA coverage halos. */
    struct MaskWalkItem {
        GravityBoxId box = GRAVITY_BOX_INVALID;
        bool opaque_chain = true;
    };
    std::vector<MaskWalkItem> stack;
    GravityLayoutBoxView rv{};
    if (!gravity_layout_get_box(layout, root_box, &rv)) return;
    for (GravityBoxId ch = rv.first_child; ch != GRAVITY_BOX_INVALID;) {
        stack.push_back(MaskWalkItem{ch, true});
        GravityLayoutBoxView cv{};
        if (!gravity_layout_get_box(layout, ch, &cv)) break;
        ch = cv.next_sibling;
    }
    constexpr uint8_t kOpaque = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    const GravityCssColor mask_white{kOpaque, kOpaque, kOpaque, kOpaque};
    for (size_t idx = 0U; idx < stack.size(); ++idx) {
        const MaskWalkItem item = stack[idx];
        GravityLayoutBoxView bv{};
        if (!gravity_layout_get_box(layout, item.box, &bv)) continue;
        if (bv.style.visibility != GRAVITY_VISIBILITY_VISIBLE) continue;
        const GravityComputedStyleExt* bext = gravity_layout_box_style_ext(layout, item.box);
        if (bv.kind == GRAVITY_BOX_TEXT && bv.text.data != nullptr && bv.text.length > 0U &&
            bv.style.font_size_px > 0.0F) {
            const bool need_glyph_mask = !(item.opaque_chain && bv.style.color.a == kOpaque);
            uint8_t mask_dec_lines = 0U;
            {
                GravityBoxId anc = bv.parent;
                GravityNodeId prev_dom = bv.dom_node;
                while (anc != GRAVITY_BOX_INVALID) {
                    GravityLayoutBoxView av{};
                    if (!gravity_layout_get_box(layout, anc, &av)) break;
                    const bool stops_prop =
                        av.style.position != GRAVITY_POSITION_STATIC ||
                        av.style.float_mode != GRAVITY_FLOAT_NONE ||
                        av.kind == GRAVITY_BOX_INLINE_BLOCK ||
                        av.kind == GRAVITY_BOX_TABLE;
                    if (av.dom_node != GRAVITY_NODE_INVALID && av.dom_node != prev_dom) {
                        const GravityComputedStyleExt* aext = gravity_layout_box_style_ext(layout, anc);
                        if (aext != nullptr && aext->text_decoration_line != 0U) {
                            const GravityCssColor dc =
                                aext->text_decoration_color.a > 0U ? aext->text_decoration_color : av.style.color;
                            if (!item.opaque_chain || dc.a < kOpaque) {
                                mask_dec_lines = static_cast<uint8_t>(mask_dec_lines | aext->text_decoration_line);
                            }
                        }
                        prev_dom = av.dom_node;
                    }
                    if (stops_prop) break;
                    anc = av.parent;
                }
                if (bext != nullptr && bext->text_decoration_line != 0U) {
                    const GravityCssColor dc =
                        bext->text_decoration_color.a > 0U ? bext->text_decoration_color : bv.style.color;
                    if (!item.opaque_chain || dc.a < kOpaque) {
                        mask_dec_lines = static_cast<uint8_t>(mask_dec_lines | bext->text_decoration_line);
                    }
                }
            }
            if (!need_glyph_mask && mask_dec_lines == 0U) continue;
            const bool is_vert = (bext != nullptr && bext->writing_mode != GRAVITY_WM_HORIZONTAL_TB);
            const bool is_up = is_vert && (bext->text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT);
            const GravityStrSpan fam_span =
                (bext != nullptr && bext->font_family[0] != '\0')
                    ? GravityStrSpan{bext->font_family, std::strlen(bext->font_family)}
                    : GravityStrSpan{nullptr, 0U};
            const bool is_it = (bext != nullptr && bext->font_italic);
            auto emit_one = [&](const GravityRect& fr, GravityStrSpan ft) {
                if (need_glyph_mask) {
                    GravityPaintCommand cmd{};
                    cmd.kind = GRAVITY_PAINT_DRAW_TEXT;
                    cmd.rect = fr;
                    cmd.font_size_px = bv.style.font_size_px;
                    cmd.font_weight = bv.style.font_weight;
                    cmd.color = mask_white;
                    cmd.text = ft;
                    cmd.vertical_text = is_vert;
                    cmd.vertical_upright = is_up;
                    cmd.direction = static_cast<uint8_t>(bv.style.direction);
                    cmd.font_family = fam_span;
                    cmd.font_italic = is_it;
                    cmd.dom_node = bv.dom_node;
                    out_cmds.push_back(cmd);
                }
                if (mask_dec_lines != 0U) {
                    GravityPaintCommand dc{};
                    dc.kind = GRAVITY_PAINT_TEXT_DECORATION;
                    dc.rect = fr;
                    dc.font_size_px = bv.style.font_size_px;
                    dc.font_weight = bv.style.font_weight;
                    dc.text = ft;
                    dc.text_decoration_line = mask_dec_lines;
                    dc.color = mask_white;
                    dc.dom_node = bv.dom_node;
                    out_cmds.push_back(dc);
                }
            };
            const size_t fcnt = gravity_layout_box_text_fragment_count(layout, item.box);
            if (fcnt > 1U) {
                for (size_t fi = 0U; fi < fcnt; ++fi) {
                    GravityTextLineFragmentView fv{};
                    if (!gravity_layout_box_text_fragment_at(layout, item.box, fi, &fv) ||
                        fv.text.data == nullptr || fv.text.length == 0U) {
                        continue;
                    }
                    list->text_storage.emplace_back(fv.text.data, fv.text.length);
                    const std::string& fs = list->text_storage.back();
                    emit_one(fv.content_box, GravityStrSpan{fs.data(), fs.size()});
                }
            } else {
                list->text_storage.emplace_back(bv.text.data, bv.text.length);
                const std::string& fs = list->text_storage.back();
                emit_one(bv.content_box, GravityStrSpan{fs.data(), fs.size()});
            }
            continue;
        }
        /* Descend into in-flow children (skip out-of-flow positioned descendants for background-clip: text). */
        if (bv.style.position == GRAVITY_POSITION_ABSOLUTE || bv.style.position == GRAVITY_POSITION_FIXED) {
            continue;
        }
        const bool child_opaque =
            item.opaque_chain && bv.style.opacity >= 1.0F &&
            (bext == nullptr || bext->mix_blend_mode == GRAVITY_BLEND_NORMAL);
        for (GravityBoxId gc = bv.first_child; gc != GRAVITY_BOX_INVALID;) {
            stack.push_back(MaskWalkItem{gc, child_opaque});
            GravityLayoutBoxView gcv{};
            if (!gravity_layout_get_box(layout, gc, &gcv)) break;
            gc = gcv.next_sibling;
        }
    }
}

void emit_box_self_paint(const GravityLayoutTree* layout,
                         GravityBoxId box_id,
                         const GravityLayoutBoxView& v,
                         const GravityComputedStyleExt* ext,
                         GravityDisplayList* list,
                         std::vector<GravityPaintCommand>& out_cmds) {
    if (v.style.visibility != GRAVITY_VISIBILITY_VISIBLE) return;

    if (v.kind == GRAVITY_BOX_TEXT && v.text.data != nullptr && v.text.length > 0U) {
        if (v.style.font_size_px <= 0.0F) return;
        list->text_storage.emplace_back(v.text.data, v.text.length);
        const std::string& stored = list->text_storage.back();
        const GravityStrSpan text_span{stored.data(), stored.size()};

        /* CSS Selectors 3/4 ::first-line: paint text run background behind glyphs */
        if (v.style.background_color.a > 0U && v.border_box.width > 0.0F && v.border_box.height > 0.0F) {
            GravityPaintCommand bg{};
            bg.kind = GRAVITY_PAINT_FILL_RECT;
            bg.rect = v.border_box;
            bg.color = v.style.background_color;
            bg.dom_node = v.dom_node;
            out_cmds.push_back(bg);
        }

        GravityCssTextShadow resolved_ts = (ext != nullptr) ? ext->text_shadow : GravityCssTextShadow{};
        if (!resolved_ts.has_shadow && v.parent != GRAVITY_BOX_INVALID) {
            const GravityComputedStyleExt* p_ext = gravity_layout_box_style_ext(layout, v.parent);
            if (p_ext != nullptr && p_ext->text_shadow.has_shadow) {
                resolved_ts = p_ext->text_shadow;
            }
        }
        const bool is_vert_txt = (ext != nullptr && ext->writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        const bool is_vert_up =
            is_vert_txt && (ext->text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT);
        const GravityStrSpan fam_span =
            (ext != nullptr && ext->font_family[0] != '\0')
                ? GravityStrSpan{ext->font_family, std::strlen(ext->font_family)}
                : GravityStrSpan{nullptr, 0U};
        const bool is_italic_txt = (ext != nullptr && ext->font_italic);
        /* Collect CSS Text Decoration Level 3 propagating lines along in-flow ancestor boxes */
        std::vector<std::pair<uint8_t, GravityCssColor>> decs;
        {
            GravityBoxId anc = v.parent;
            GravityNodeId prev_dom = v.dom_node;
            while (anc != GRAVITY_BOX_INVALID) {
                GravityLayoutBoxView av{};
                if (!gravity_layout_get_box(layout, anc, &av)) break;
                if (av.style.position != GRAVITY_POSITION_STATIC || av.style.float_mode != GRAVITY_FLOAT_NONE ||
                    av.kind == GRAVITY_BOX_INLINE_BLOCK || av.kind == GRAVITY_BOX_TABLE) {
                    if (av.dom_node != GRAVITY_NODE_INVALID && av.dom_node != prev_dom) {
                        const GravityComputedStyleExt* aext = gravity_layout_box_style_ext(layout, anc);
                        if (aext != nullptr && aext->text_decoration_line != 0U) {
                            const GravityCssColor dc =
                                aext->text_decoration_color.a > 0U ? aext->text_decoration_color : av.style.color;
                            if (dc.a > 0U) decs.emplace_back(aext->text_decoration_line, dc);
                        }
                    }
                    break;
                }
                if (av.dom_node != GRAVITY_NODE_INVALID && av.dom_node != prev_dom) {
                    const GravityComputedStyleExt* aext = gravity_layout_box_style_ext(layout, anc);
                    if (aext != nullptr && aext->text_decoration_line != 0U) {
                        const GravityCssColor dc =
                            aext->text_decoration_color.a > 0U ? aext->text_decoration_color : av.style.color;
                        if (dc.a > 0U) decs.emplace_back(aext->text_decoration_line, dc);
                    }
                    prev_dom = av.dom_node;
                }
                anc = av.parent;
            }
            if (ext != nullptr && ext->text_decoration_line != 0U) {
                const GravityCssColor dc =
                    ext->text_decoration_color.a > 0U ? ext->text_decoration_color : v.style.color;
                if (dc.a > 0U) decs.emplace_back(ext->text_decoration_line, dc);
            }
        }
        const auto emit_text_fragment = [&](const GravityRect& frag_rect, const GravityStrSpan& frag_text) {
            if (resolved_ts.has_shadow && resolved_ts.color.a > 0U) {
                GravityPaintCommand ts{};
                ts.kind = GRAVITY_PAINT_TEXT_SHADOW;
                ts.rect = frag_rect;
                ts.font_size_px = v.style.font_size_px;
                ts.font_weight = v.style.font_weight;
                ts.color = resolved_ts.color;
                ts.text = frag_text;
                ts.text_shadow = resolved_ts;
                ts.vertical_text = is_vert_txt;
                ts.vertical_upright = is_vert_up;
                ts.direction = static_cast<uint8_t>(v.style.direction);
                ts.font_family = fam_span;
                ts.font_italic = is_italic_txt;
                ts.dom_node = v.dom_node;
                out_cmds.push_back(ts);
            }

            if (v.style.color.a > 0U) {
                GravityPaintCommand cmd{};
                cmd.kind = GRAVITY_PAINT_DRAW_TEXT;
                cmd.rect = frag_rect;
                GravityBoxId anc = v.parent;
                constexpr size_t kMaxStickyWalk = 4U;
                for (size_t s = 0U; s < kMaxStickyWalk && anc != GRAVITY_BOX_INVALID; ++s) {
                    GravityLayoutBoxView av{};
                    if (!gravity_layout_get_box(layout, anc, &av)) break;
                    if (av.style.position == GRAVITY_POSITION_STICKY) {
                        cmd.rect.x = std::round(cmd.rect.x);
                        break;
                    }
                    anc = av.parent;
                }
                cmd.font_size_px = v.style.font_size_px;
                cmd.font_weight = v.style.font_weight;
                cmd.color = v.style.color;
                cmd.text = frag_text;
                cmd.vertical_text = is_vert_txt;
                cmd.vertical_upright = is_vert_up;
                cmd.direction = static_cast<uint8_t>(v.style.direction);
                cmd.font_family = fam_span;
                cmd.font_italic = is_italic_txt;
                cmd.dom_node = v.dom_node;
                out_cmds.push_back(cmd);
            }

            for (size_t di = decs.size(); di > 0U; --di) {
                GravityPaintCommand dc{};
                dc.kind = GRAVITY_PAINT_TEXT_DECORATION;
                dc.rect = frag_rect;
                dc.font_size_px = v.style.font_size_px;
                dc.font_weight = v.style.font_weight;
                dc.text = frag_text;
                dc.text_decoration_line = decs[di - 1U].first;
                dc.color = decs[di - 1U].second;
                dc.dom_node = v.dom_node;
                out_cmds.push_back(dc);
            }
        };

        const size_t frag_count = gravity_layout_box_text_fragment_count(layout, box_id);
        if (frag_count > 1U) {
            for (size_t fi = 0U; fi < frag_count; ++fi) {
                GravityTextLineFragmentView fv{};
                if (!gravity_layout_box_text_fragment_at(layout, box_id, fi, &fv) ||
                    fv.text.data == nullptr || fv.text.length == 0U) {
                    continue;
                }
                list->text_storage.emplace_back(fv.text.data, fv.text.length);
                const std::string& fstored = list->text_storage.back();
                emit_text_fragment(fv.content_box, GravityStrSpan{fstored.data(), fstored.size()});
            }
        } else if (v.content_box.width > 0.0F || v.content_box.height > 0.0F) {
            emit_text_fragment(v.content_box, text_span);
        }
        (void)box_id;
        return;
    }

    if (v.border_box.width <= 0.0F || v.border_box.height <= 0.0F) {
        return;
    }

    /* CSS Fragmentation 3 §5 / CSS 2.2 §9.4.2: when a non-replaced horizontal inline box wraps
       across 2+ line fragments, emit backgrounds and sliced borders per line fragment rather than
       across the union bounding box (prevents full-width border-bottom spanning across wrapped lines). */
    constexpr float kInlineLineMatchEpsPx = 0.75F;
    constexpr float kInlineTrimMinDeltaPx = 1.0F;
    constexpr float kInlineLineBandMinEpsPx = 2.0F;
    constexpr float kInlineSameLineOverlapRatio = 0.5F;
    constexpr float kInlineHalf = 0.5F;
    constexpr float kDefaultFontBoxRatio =
        static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
        static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN);

    auto trim_inline_box_to_font_height = [&](GravityLayoutBoxView& bv) noexcept {
        if (bv.style.font_size_px <= 0.0F || bv.style.line_height_px <= 0.0F) return;
        const float font_box_h = std::round(bv.style.font_size_px * kDefaultFontBoxRatio);
        if (std::fabs(bv.content_box.height - bv.style.line_height_px) <= kInlineLineMatchEpsPx &&
            bv.content_box.height > font_box_h + kInlineTrimMinDeltaPx) {
            const float trim_total = bv.content_box.height - font_box_h;
            const float trim_top = std::floor(trim_total * kInlineHalf);
            bv.content_box.y += trim_top;
            bv.content_box.height = font_box_h;
            bv.border_box.y += trim_top;
            bv.border_box.height = std::max(0.0F, bv.border_box.height - trim_total);
        }
    };

    std::vector<GravityLayoutBoxView> inline_frag_views;
    const bool inline_has_special_paint =
        v.style.background_gradient.has_gradient ||
        (ext != nullptr &&
         (box_area_from_legacy_clip(ext->background_clip) == GRAVITY_BOX_AREA_TEXT ||
          ext->border_image.active || ext->box_shadow_inset || ext->extra_shadow_count > 0U ||
          ext->extra_bg_layer_count > 0U || ext->background_image_url[0] != '\0' ||
          (ext->outline_style != GRAVITY_BORDER_NONE && ext->outline_width.value > 0.0F))) ||
        v.style.box_shadow.has_shadow;
    if (!inline_has_special_paint &&
        v.kind == GRAVITY_BOX_INLINE &&
        (ext == nullptr || ext->writing_mode == GRAVITY_WM_HORIZONTAL_TB) &&
        v.first_child != GRAVITY_BOX_INVALID) {
        std::vector<GravityRect> raw_rects;
        std::vector<GravityBoxId> walk_stk;
        walk_stk.push_back(v.first_child);
        bool pure_inline_subtree = true;
        while (!walk_stk.empty() && pure_inline_subtree) {
            const GravityBoxId cid = walk_stk.back();
            walk_stk.pop_back();
            for (GravityBoxId cur = cid; cur != GRAVITY_BOX_INVALID;) {
                GravityLayoutBoxView cv{};
                if (!gravity_layout_get_box(layout, cur, &cv)) {
                    pure_inline_subtree = false;
                    break;
                }
                if (cv.style.position == GRAVITY_POSITION_ABSOLUTE ||
                    cv.style.position == GRAVITY_POSITION_FIXED ||
                    cv.style.float_mode != GRAVITY_FLOAT_NONE) {
                    cur = cv.next_sibling;
                    continue;
                }
                if (cv.kind == GRAVITY_BOX_TEXT) {
                    const size_t fc = gravity_layout_box_text_fragment_count(layout, cur);
                    if (fc > 1U) {
                        for (size_t fi = 0U; fi < fc; ++fi) {
                            GravityTextLineFragmentView fv{};
                            if (gravity_layout_box_text_fragment_at(layout, cur, fi, &fv) &&
                                fv.content_box.width > 0.0F && fv.content_box.height > 0.0F) {
                                raw_rects.push_back(fv.content_box);
                            }
                        }
                    } else if (cv.content_box.width > 0.0F && cv.content_box.height > 0.0F) {
                        raw_rects.push_back(cv.content_box);
                    }
                } else if (cv.kind == GRAVITY_BOX_INLINE) {
                    if (cv.first_child != GRAVITY_BOX_INVALID) walk_stk.push_back(cv.first_child);
                } else if (cv.kind == GRAVITY_BOX_INLINE_BLOCK) {
                    if (cv.border_box.width > 0.0F && cv.border_box.height > 0.0F) {
                        raw_rects.push_back(cv.border_box);
                    }
                } else {
                    pure_inline_subtree = false;
                    break;
                }
                cur = cv.next_sibling;
            }
        }
        if (pure_inline_subtree && raw_rects.size() >= 2U) {
            std::sort(raw_rects.begin(), raw_rects.end(),
                      [](const GravityRect& a, const GravityRect& b) noexcept {
                          const float ca = a.y + a.height * kInlineHalf;
                          const float cb = b.y + b.height * kInlineHalf;
                          if (ca != cb) return ca < cb;
                          return a.x < b.x;
                      });
            std::vector<GravityRect> line_rects;
            for (const GravityRect& r : raw_rects) {
                const float r_cy = r.y + r.height * kInlineHalf;
                bool merged = false;
                for (GravityRect& lr : line_rects) {
                    const float lr_cy = lr.y + lr.height * kInlineHalf;
                    const float ov_top = std::max(lr.y, r.y);
                    const float ov_bot = std::min(lr.y + lr.height, r.y + r.height);
                    const float min_h = std::min(lr.height, r.height);
                    const bool same_line =
                        (ov_bot - ov_top >= min_h * kInlineSameLineOverlapRatio) ||
                        (std::fabs(r_cy - lr_cy) <= kInlineLineBandMinEpsPx);
                    if (same_line) {
                        const float nx0 = std::min(lr.x, r.x);
                        const float ny0 = std::min(lr.y, r.y);
                        const float nx1 = std::max(lr.x + lr.width, r.x + r.width);
                        const float ny1 = std::max(lr.y + lr.height, r.y + r.height);
                        lr = GravityRect{nx0, ny0, nx1 - nx0, ny1 - ny0};
                        merged = true;
                        break;
                    }
                }
                if (!merged) line_rects.push_back(r);
            }
            if (line_rects.size() >= 2U) {
                std::sort(line_rects.begin(), line_rects.end(),
                          [](const GravityRect& a, const GravityRect& b) noexcept {
                              return a.y < b.y;
                          });
                const bool is_rtl_inline = (v.style.direction == GRAVITY_DIRECTION_RTL);
                inline_frag_views.reserve(line_rects.size());
                for (size_t fi = 0U; fi < line_rects.size(); ++fi) {
                    const bool is_first = (fi == 0U);
                    const bool is_last = (fi + 1U == line_rects.size());
                    const bool keep_left = is_rtl_inline ? is_last : is_first;
                    const bool keep_right = is_rtl_inline ? is_first : is_last;
                    GravityLayoutBoxView fv = v;
                    fv.padding.left = keep_left ? v.padding.left : 0.0F;
                    fv.padding.right = keep_right ? v.padding.right : 0.0F;
                    fv.border.left = keep_left ? v.border.left : 0.0F;
                    fv.border.right = keep_right ? v.border.right : 0.0F;
                    if (!keep_left) {
                        fv.style.border_radius.top_left = 0.0F;
                        fv.style.border_radius.bottom_left = 0.0F;
                    }
                    if (!keep_right) {
                        fv.style.border_radius.top_right = 0.0F;
                        fv.style.border_radius.bottom_right = 0.0F;
                    }
                    fv.content_box = line_rects[fi];
                    fv.border_box = GravityRect{
                        fv.content_box.x - fv.padding.left - fv.border.left,
                        fv.content_box.y - fv.padding.top - fv.border.top,
                        fv.content_box.width + fv.padding.left + fv.padding.right +
                            fv.border.left + fv.border.right,
                        fv.content_box.height + fv.padding.top + fv.padding.bottom +
                            fv.border.top + fv.border.bottom};
                    trim_inline_box_to_font_height(fv);
                    inline_frag_views.push_back(fv);
                }
            }
        }
    }

    if (!inline_frag_views.empty()) {
        for (const GravityLayoutBoxView& fv : inline_frag_views) {
            if (fv.border_box.width <= 0.0F || fv.border_box.height <= 0.0F) continue;
            if (box_id != list->propagated_bg_box) {
                GravityRect bg_rect = fv.border_box;
                GravityCssCornerRadii bg_radii = fv.style.border_radius;
                const uint8_t clip_mode = ext != nullptr ? ext->background_clip : 0U;
                if (clip_mode == kLegacyBgClipPaddingBox) {
                    bg_rect = compute_padding_box(fv);
                    bg_radii = compute_box_area_radii(fv, GRAVITY_BOX_AREA_PADDING_BOX);
                } else if (clip_mode == kLegacyBgClipContentBox) {
                    bg_rect = fv.content_box;
                    bg_radii = compute_box_area_radii(fv, GRAVITY_BOX_AREA_CONTENT_BOX);
                }
                const GravityCssBoxArea default_origin_area =
                    (ext != nullptr && ext->has_background_origin)
                        ? ext->background_origin
                        : GRAVITY_BOX_AREA_PADDING_BOX;
                const GravityRect grad_origin = compute_box_area_rect(fv, default_origin_area);
                emit_box_background_commands(bg_rect, bg_radii, fv, ext, out_cmds, nullptr, &grad_origin, true,
                                             nullptr, nullptr);
            }
            if (has_non_zero_borders(fv.border)) {
                GravityPaintCommand brd{};
                brd.kind = GRAVITY_PAINT_STROKE_BORDER;
                brd.rect = fv.border_box;
                brd.border_widths = fv.border;
                brd.radii = fv.style.border_radius;
                for (size_t e = 0U; e < 4U; ++e) brd.border_styles[e] = fv.style.border_style[e];
                brd.border_colors[0] = fv.style.border_top_color;
                brd.border_colors[1] = fv.style.border_right_color;
                brd.border_colors[2] = fv.style.border_bottom_color;
                brd.border_colors[3] = fv.style.border_left_color;
                brd.dom_node = fv.dom_node;
                out_cmds.push_back(brd);
            }
        }
        return;
    }

    /* CSS 2.2 §10.6.1: For non-replaced inline boxes, background and border height wraps the font
       content area (not an expanded line-height). When a single-line inline box's content box equals
       an expanded line-height > normal font content height, center the painted box to the font area. */
    GravityLayoutBoxView v_paint = v;
    if (v.kind == GRAVITY_BOX_INLINE &&
        (ext == nullptr || ext->writing_mode == GRAVITY_WM_HORIZONTAL_TB) &&
        v.style.font_size_px > 0.0F && v.style.line_height_px > 0.0F) {
        const float font_box_h = std::round(v.style.font_size_px * kDefaultFontBoxRatio);
        if (std::fabs(v.content_box.height - v.style.line_height_px) <= kInlineLineMatchEpsPx &&
            v.content_box.height > font_box_h + kInlineTrimMinDeltaPx) {
            bool pure_inline_text = (v.first_child != GRAVITY_BOX_INVALID);
            for (GravityBoxId ch = v.first_child; ch != GRAVITY_BOX_INVALID && pure_inline_text; ) {
                GravityLayoutBoxView cv{};
                if (!gravity_layout_get_box(layout, ch, &cv)) {
                    pure_inline_text = false;
                    break;
                }
                if (cv.kind != GRAVITY_BOX_TEXT && cv.kind != GRAVITY_BOX_INLINE) {
                    pure_inline_text = false;
                    break;
                }
                ch = cv.next_sibling;
            }
            if (pure_inline_text) {
                trim_inline_box_to_font_height(v_paint);
            }
        }
    }

    /* Outset shadows (last declared paints underneath first) */
    if (ext != nullptr) {
        for (size_t si = ext->extra_shadow_count; si > 0U; --si) {
            const size_t idx = si - 1U;
            if (!ext->extra_shadows_inset[idx] && ext->extra_shadows[idx].has_shadow) {
                GravityPaintCommand sh{};
                sh.kind = GRAVITY_PAINT_BOX_SHADOW;
                sh.rect = v_paint.border_box;
                sh.radii = v_paint.style.border_radius;
                sh.box_shadow = ext->extra_shadows[idx];
                sh.shadow_inset = false;
                sh.dom_node = v_paint.dom_node;
                out_cmds.push_back(sh);
            }
        }
    }
    if (v_paint.style.box_shadow.has_shadow && (ext == nullptr || !ext->box_shadow_inset)) {
        GravityPaintCommand sh{};
        sh.kind = GRAVITY_PAINT_BOX_SHADOW;
        sh.rect = v_paint.border_box;
        sh.radii = v_paint.style.border_radius;
        sh.box_shadow = v_paint.style.box_shadow;
        sh.shadow_inset = false;
        sh.dom_node = v_paint.dom_node;
        out_cmds.push_back(sh);
    }

    const GravityNodeId bg_node = (v_paint.pseudo_kind != 0U) ? v_paint.pseudo_host_node : v_paint.dom_node;
    const uint8_t bg_role =
        (v_paint.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE))
            ? static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE_BACKGROUND)
            : (v_paint.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER))
                  ? static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER_BACKGROUND)
                  : static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND);
    const StoredNodeImage* bg_img_bound =
        (bg_node != GRAVITY_NODE_INVALID) ? find_node_image(list, bg_node, bg_role) : nullptr;

    if (box_id != list->propagated_bg_box && !is_table_internal_layer_display(v_paint)) {
        GravityRect bg_rect = v_paint.border_box;
        GravityCssCornerRadii bg_radii = v_paint.style.border_radius;
        const uint8_t clip_mode = ext != nullptr ? ext->background_clip : 0U;
        const bool collapsed_cell_clip =
            (clip_mode == 0U && v_paint.kind == GRAVITY_BOX_TABLE_CELL &&
             v_paint.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE);
        if (v_paint.kind == GRAVITY_BOX_TABLE_CELL) {
            const GravityRect ancestor_clip = v_paint.border_box;
            emit_cell_ancestor_table_backgrounds(layout, box_id, v_paint, ancestor_clip, bg_radii, list, out_cmds);
        }
        if (clip_mode == kLegacyBgClipPaddingBox) {
            bg_rect = compute_padding_box(v_paint);
            bg_radii = compute_box_area_radii(v_paint, GRAVITY_BOX_AREA_PADDING_BOX);
        } else if (collapsed_cell_clip) {
            bg_rect = compute_collapsed_cell_bg_rect(layout, v_paint);
            bg_radii = compute_box_area_radii(v_paint, GRAVITY_BOX_AREA_PADDING_BOX);
        } else if (clip_mode == kLegacyBgClipContentBox) {
            bg_rect = v_paint.content_box;
            bg_radii = compute_box_area_radii(v_paint, GRAVITY_BOX_AREA_CONTENT_BOX);
        }
        const GravityCssBoxArea default_origin_area =
            (ext != nullptr && ext->has_background_origin) ? ext->background_origin : GRAVITY_BOX_AREA_PADDING_BOX;
        const GravityRect grad_origin =
            collapsed_cell_clip ? bg_rect : compute_box_area_rect(v_paint, default_origin_area);

        const BgTextMaskCtx box_text_mask{layout, box_id, list, v_paint.border_box, v_paint.dom_node};
        bool text_clip_open = false;
        emit_box_background_commands(bg_rect, bg_radii, v_paint, ext, out_cmds, nullptr, &grad_origin, true,
                                     &box_text_mask, &text_clip_open);

        const StoredNodeImage* bg_url_img = find_box_bg_url_image(v_paint, ext, list);
        if (bg_url_img != nullptr && bg_rect.width > 0.0F && bg_rect.height > 0.0F) {
            const GravityCssBackgroundLayer* bl = nullptr;
            if (ext != nullptr && ext->extra_bg_layer_count > 0U) {
                for (uint8_t li = 0U; li < ext->extra_bg_layer_count; ++li) {
                    if (ext->bg_layers[li].active && !ext->bg_layers[li].gradient.has_gradient) {
                        bl = &ext->bg_layers[li];
                        break;
                    }
                }
                if (bl == nullptr) bl = &ext->bg_layers[0];
            }
            const GravityCssBoxArea img_clip_area =
                (bl != nullptr && bl->has_clip) ? bl->clip : box_area_from_legacy_clip(clip_mode);
            const GravityCssBoxArea img_origin_area =
                (bl != nullptr && bl->has_origin) ? bl->origin : default_origin_area;
            const bool img_border_area = (img_clip_area == GRAVITY_BOX_AREA_STROKE_BOX);
            const GravityRect img_clip_rect =
                (img_clip_area == GRAVITY_BOX_AREA_TEXT || img_clip_area == GRAVITY_BOX_AREA_STROKE_BOX)
                    ? v_paint.border_box
                    : (collapsed_cell_clip ? bg_rect : compute_box_area_rect(v_paint, img_clip_area));
            const GravityCssCornerRadii img_clip_radii =
                (img_clip_area == GRAVITY_BOX_AREA_TEXT || img_clip_area == GRAVITY_BOX_AREA_STROKE_BOX)
                    ? clamp_corner_radii_for_box(v_paint.style.border_radius, v_paint.border_box.width,
                                                 v_paint.border_box.height)
                    : (collapsed_cell_clip ? bg_radii : compute_box_area_radii(v_paint, img_clip_area));
            const GravityRect img_origin =
                collapsed_cell_clip ? img_clip_rect : compute_box_area_rect(v_paint, img_origin_area);
            set_text_clip_layer_state(img_clip_area == GRAVITY_BOX_AREA_TEXT, &box_text_mask, text_clip_open,
                                      out_cmds);
            emit_background_url_image_layer(*bg_url_img, bl, img_clip_rect, img_clip_radii, img_origin,
                                            img_border_area, v_paint, out_cmds);
        }

        set_text_clip_layer_state(false, &box_text_mask, text_clip_open, out_cmds);
    }

    const GravityNodeId img_node = (v.pseudo_kind != 0U) ? v.pseudo_host_node : v.dom_node;
    const StoredNodeImage* baked_img =
        (v.pseudo_kind == GRAVITY_NODE_IMAGE_CONTENT)
            ? find_node_image(list, img_node, GRAVITY_NODE_IMAGE_CONTENT_BAKED_TRANSFORM)
            : nullptr;
    const StoredNodeImage* ov_img =
        (v.pseudo_kind == GRAVITY_NODE_IMAGE_CONTENT &&
         v.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
         v.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE)
            ? find_node_image(list, img_node, GRAVITY_NODE_IMAGE_OVERFLOW_CONTENT)
            : nullptr;
    const bool use_content_img_box = (v.content_box.width > 0.0F && v.content_box.height > 0.0F);
    const GravityCssCornerRadii replaced_radii =
        use_content_img_box ? compute_box_area_radii(v, GRAVITY_BOX_AREA_CONTENT_BOX)
                            : clamp_corner_radii_for_box(v.style.border_radius, v.border_box.width,
                                                         v.border_box.height);
    if (baked_img != nullptr) {
        GravityPaintCommand im{};
        im.kind = GRAVITY_PAINT_DRAW_IMAGE;
        im.rect = use_content_img_box ? v.content_box : v.border_box;
        im.radii = replaced_radii;
        im.image_rgba = baked_img->rgba.data();
        im.image_width = baked_img->width;
        im.image_height = baked_img->height;
        im.dom_node = v.dom_node;
        out_cmds.push_back(im);
    } else if (ov_img != nullptr) {
        /* CSS Overflow 3 §3.1: replaced element with overflow: visible does not clip via border-radius. */
        GravityPaintCommand im{};
        im.kind = GRAVITY_PAINT_DRAW_IMAGE;
        const GravityRect base_r = use_content_img_box ? v.content_box : v.border_box;
        im.rect = GravityRect{base_r.x, base_r.y, static_cast<float>(ov_img->width),
                              static_cast<float>(ov_img->height)};
        im.radii = GravityCssCornerRadii{};
        im.image_rgba = ov_img->rgba.data();
        im.image_width = ov_img->width;
        im.image_height = ov_img->height;
        im.dom_node = v.dom_node;
        out_cmds.push_back(im);
    } else if (const StoredNodeImage* img = find_node_image(list, img_node, v.pseudo_kind)) {
        GravityPaintCommand im{};
        im.kind = GRAVITY_PAINT_DRAW_IMAGE;
        im.rect = use_content_img_box ? v.content_box : v.border_box;
        im.radii = replaced_radii;
        im.image_rgba = img->rgba.data();
        im.image_width = img->width;
        im.image_height = img->height;
        im.dom_node = v.dom_node;
        out_cmds.push_back(im);
    }

    /* Inset shadows (paint over background, inside border padding-box) */
    const GravityRect inset_rect = compute_padding_box(v_paint);
    const GravityCssCornerRadii inset_radii = compute_box_area_radii(v_paint, GRAVITY_BOX_AREA_PADDING_BOX);
    if (ext != nullptr) {
        for (size_t si = ext->extra_shadow_count; si > 0U; --si) {
            const size_t idx = si - 1U;
            if (ext->extra_shadows_inset[idx] && ext->extra_shadows[idx].has_shadow) {
                GravityPaintCommand sh{};
                sh.kind = GRAVITY_PAINT_BOX_SHADOW;
                sh.rect = inset_rect;
                sh.radii = inset_radii;
                sh.box_shadow = ext->extra_shadows[idx];
                sh.shadow_inset = true;
                sh.dom_node = v_paint.dom_node;
                out_cmds.push_back(sh);
            }
        }
    }
    if (v_paint.style.box_shadow.has_shadow && ext != nullptr && ext->box_shadow_inset) {
        GravityPaintCommand sh{};
        sh.kind = GRAVITY_PAINT_BOX_SHADOW;
        sh.rect = inset_rect;
        sh.radii = inset_radii;
        sh.box_shadow = v_paint.style.box_shadow;
        sh.shadow_inset = true;
        sh.dom_node = v_paint.dom_node;
        out_cmds.push_back(sh);
    }

    const bool skip_collapsed_stroke =
        (v_paint.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE &&
         (v_paint.kind == GRAVITY_BOX_TABLE_CELL ||
          (v_paint.kind == GRAVITY_BOX_TABLE && has_collapsed_table_segs(layout, box_id))));
    bool emitted_border_image = false;
    if (!skip_collapsed_stroke && ext != nullptr && ext->border_image.active) {
        const bool has_bi_img = (ext->border_image.has_source_url && bg_img_bound != nullptr);
        const bool has_bi_grad = (!ext->border_image.has_source_url &&
                                  ext->border_image.gradient.has_gradient &&
                                  ext->border_image.gradient.stop_count >= 1U);
        if (has_bi_img || has_bi_grad) {
            GravityPaintCommand bi{};
            bi.kind = GRAVITY_PAINT_BORDER_IMAGE;
            bi.rect = v_paint.border_box;
            bi.border_widths = v_paint.border;
            bi.border_image = ext->border_image;
            if (has_bi_img) {
                bi.image_rgba = bg_img_bound->rgba.data();
                bi.image_width = bg_img_bound->width;
                bi.image_height = bg_img_bound->height;
            }
            bi.dom_node = v_paint.dom_node;
            out_cmds.push_back(bi);
            emitted_border_image = true;
        }
    }
    if (!skip_collapsed_stroke && !emitted_border_image && has_non_zero_borders(v_paint.border)) {
        GravityPaintCommand brd{};
        brd.kind = GRAVITY_PAINT_STROKE_BORDER;
        brd.rect = v_paint.border_box;
        brd.border_widths = v_paint.border;
        brd.radii = v_paint.style.border_radius;
        for (size_t e = 0U; e < 4U; ++e) brd.border_styles[e] = v_paint.style.border_style[e];
        brd.border_colors[0] = v_paint.style.border_top_color;
        brd.border_colors[1] = v_paint.style.border_right_color;
        brd.border_colors[2] = v_paint.style.border_bottom_color;
        brd.border_colors[3] = v_paint.style.border_left_color;
        brd.dom_node = v_paint.dom_node;
        out_cmds.push_back(brd);
    }

    uint32_t mc_count = 0U;
    float mc_col_w = 0.0F;
    float mc_gap = 0.0F;
    GravityMulticolProjectionView mc_pv{};
    const bool has_mc_pv = gravity_layout_box_multicol_projection(layout, box_id, &mc_pv);
    if (ext != nullptr && ext->column_rule_style != GRAVITY_BORDER_NONE &&
        ext->column_rule_style != GRAVITY_BORDER_HIDDEN && ext->column_rule_width_px > 0.0F &&
        gravity_layout_box_multicol_geometry(layout, box_id, &mc_count, &mc_col_w, &mc_gap) &&
        mc_count > 1U && v.content_box.height > 0.0F) {
        constexpr float kHalfGap = 0.5F;
        const float rw = ext->column_rule_width_px;
        if (has_mc_pv && mc_pv.is_vert) {
            for (uint32_t ci = 0U; ci + 1U < mc_count; ++ci) {
                const float gap_start =
                    mc_pv.rtl
                        ? (v.content_box.y + v.content_box.height -
                           static_cast<float>(ci + 1U) * mc_col_w -
                           static_cast<float>(ci + 1U) * mc_gap)
                        : (v.content_box.y + static_cast<float>(ci) * (mc_col_w + mc_gap) + mc_col_w);
                const float ry = gap_start + (mc_gap - rw) * kHalfGap;
                GravityPaintCommand cr{};
                cr.kind = GRAVITY_PAINT_STROKE_BORDER;
                cr.rect = GravityRect{v.content_box.x, ry, v.content_box.width, rw};
                cr.border_widths = GravityEdgeSizes{rw, 0.0F, 0.0F, 0.0F};
                cr.border_styles[0] = ext->column_rule_style;
                cr.border_colors[0] = ext->column_rule_color;
                cr.dom_node = v.dom_node;
                out_cmds.push_back(cr);
            }
        } else {
            for (uint32_t ci = 0U; ci + 1U < mc_count; ++ci) {
                const float gap_start =
                    (has_mc_pv && mc_pv.rtl)
                        ? (v.content_box.x + v.content_box.width -
                           static_cast<float>(ci + 1U) * mc_col_w -
                           static_cast<float>(ci + 1U) * mc_gap)
                        : (v.content_box.x + static_cast<float>(ci) * (mc_col_w + mc_gap) + mc_col_w);
                const float rx = gap_start + (mc_gap - rw) * kHalfGap;
                GravityPaintCommand cr{};
                cr.kind = GRAVITY_PAINT_STROKE_BORDER;
                cr.rect = GravityRect{rx, v.content_box.y, rw, v.content_box.height};
                cr.border_widths = GravityEdgeSizes{0.0F, 0.0F, 0.0F, rw};
                cr.border_styles[3] = ext->column_rule_style;
                cr.border_colors[3] = ext->column_rule_color;
                cr.dom_node = v.dom_node;
                out_cmds.push_back(cr);
            }
        }
    }

    if (ext != nullptr && ext->outline_style != GRAVITY_BORDER_NONE &&
        ext->outline_style != GRAVITY_BORDER_HIDDEN && ext->outline_width.value > 0.0F &&
        std::isfinite(ext->outline_width.value)) {
        const float ow = ext->outline_width.value;
        const float off = std::isfinite(ext->outline_offset_px) ? ext->outline_offset_px : 0.0F;
        const float expand = ow + off;
        GravityPaintCommand out_cmd{};
        out_cmd.kind = GRAVITY_PAINT_STROKE_BORDER;
        out_cmd.rect = GravityRect{v.border_box.x - expand, v.border_box.y - expand,
                                   std::max(0.0F, v.border_box.width + expand * kBothSidesMultiplier),
                                   std::max(0.0F, v.border_box.height + expand * kBothSidesMultiplier)};
        out_cmd.border_widths = GravityEdgeSizes{ow, ow, ow, ow};
        /* CSS Basic UI 4 §4.1: outline follows the box's used border-radius curve adjusted by outline-offset. */
        const GravityCssCornerRadii used_br =
            clamp_corner_radii_for_box(v.style.border_radius, v.border_box.width, v.border_box.height);
        if (has_any_corner_radius(used_br)) {
            auto outline_outer_radius = [](float r, float offset_px, float width_px) noexcept -> float {
                if (r <= 0.0F) return 0.0F;
                const float inner_r = (offset_px >= 0.0F) ? expand_corner_radius_outward(r, offset_px)
                                                          : std::max(0.0F, r + offset_px);
                return (inner_r > 0.0F) ? (inner_r + width_px) : std::max(0.0F, r + offset_px + width_px);
            };
            const GravityCssCornerRadii raw_out_radii{
                outline_outer_radius(used_br.top_left, off, ow),
                outline_outer_radius(used_br.top_right, off, ow),
                outline_outer_radius(used_br.bottom_right, off, ow),
                outline_outer_radius(used_br.bottom_left, off, ow)};
            out_cmd.radii = clamp_corner_radii_for_box(raw_out_radii, out_cmd.rect.width, out_cmd.rect.height);
        }
        for (size_t e = 0U; e < 4U; ++e) {
            out_cmd.border_styles[e] = ext->outline_style;
            out_cmd.border_colors[e] = ext->outline_color;
        }
        out_cmd.dom_node = v.dom_node;
        out_cmds.push_back(out_cmd);
    }

    /* CSS Lists 3 §3: paint list-item outside markers (disc, circle, square, decimal, alpha, roman). */
    if (v.style.display == GRAVITY_DISPLAY_LIST_ITEM && v.pseudo_kind == 0U &&
        v.style.visibility == GRAVITY_VISIBILITY_VISIBLE && v.style.color.a > 0U &&
        ext != nullptr && ext->list_style_type != GRAVITY_LIST_NONE && !ext->list_style_inside) {
        const float fs = v.style.font_size_px > 0.0F
                             ? v.style.font_size_px
                             : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        const float lh = v.style.line_height_px > 0.0F ? v.style.line_height_px : (fs * 1.2F);
        constexpr float kListBulletDiameterRatio = 0.34F;
        constexpr float kListBulletGapRatio = 0.72F;
        constexpr float kListCircleStrokeRatio = 0.075F;
        constexpr float kListHalf = 0.5F;
        constexpr float kListMinDiameterPx = 3.0F;
        constexpr float kListMinStrokePx = 1.0F;
        const bool is_rtl_li = (v.style.direction == GRAVITY_DIRECTION_RTL);
        const float line_cy = v.content_box.y + lh * kListHalf;
        const GravityCssListStyleType lst = ext->list_style_type;

        if (lst == GRAVITY_LIST_DISC || lst == GRAVITY_LIST_CIRCLE || lst == GRAVITY_LIST_SQUARE) {
            const float dia = std::max(kListMinDiameterPx, std::round(fs * kListBulletDiameterRatio));
            const float gap = fs * kListBulletGapRatio;
            const float mx = is_rtl_li ? (v.content_box.x + v.content_box.width + gap)
                                       : (v.content_box.x - gap - dia);
            const float my = std::round(line_cy - dia * kListHalf);
            GravityPaintCommand mk{};
            mk.rect = GravityRect{mx, my, dia, dia};
            mk.dom_node = v.dom_node;
            if (lst == GRAVITY_LIST_CIRCLE) {
                const float sw = std::max(kListMinStrokePx, std::round(fs * kListCircleStrokeRatio));
                mk.kind = GRAVITY_PAINT_STROKE_BORDER;
                mk.border_widths = GravityEdgeSizes{sw, sw, sw, sw};
                const float rad = dia * kListHalf;
                mk.radii = GravityCssCornerRadii{rad, rad, rad, rad};
                for (size_t e = 0U; e < 4U; ++e) {
                    mk.border_styles[e] = GRAVITY_BORDER_SOLID;
                    mk.border_colors[e] = v.style.color;
                }
            } else {
                mk.kind = GRAVITY_PAINT_FILL_RECT;
                mk.color = v.style.color;
                if (lst == GRAVITY_LIST_DISC) {
                    const float rad = dia * kListHalf;
                    mk.radii = GravityCssCornerRadii{rad, rad, rad, rad};
                }
            }
            out_cmds.push_back(mk);
        } else {
            uint32_t ordinal = 1U;
            if (v.parent != GRAVITY_BOX_INVALID) {
                GravityLayoutBoxView pv{};
                if (gravity_layout_get_box(layout, v.parent, &pv)) {
                    for (GravityBoxId sib = pv.first_child;
                         sib != GRAVITY_BOX_INVALID && sib != box_id;) {
                        GravityLayoutBoxView sv{};
                        if (!gravity_layout_get_box(layout, sib, &sv)) break;
                        if (sv.style.display == GRAVITY_DISPLAY_LIST_ITEM) ++ordinal;
                        sib = sv.next_sibling;
                    }
                }
            }
            auto format_roman = [](uint32_t num, bool upper) -> std::string {
                if (num == 0U || num > 3999U) return std::to_string(num);
                static constexpr uint32_t kVals[] = {1000U, 900U, 500U, 400U, 100U, 90U, 50U, 40U, 10U, 9U, 5U, 4U, 1U};
                static constexpr const char* kUp[] = {"M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX", "V", "IV", "I"};
                static constexpr const char* kLo[] = {"m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
                std::string res;
                for (size_t ri = 0U; ri < 13U; ++ri) {
                    while (num >= kVals[ri]) {
                        res.append(upper ? kUp[ri] : kLo[ri]);
                        num -= kVals[ri];
                    }
                }
                return res;
            };
            auto format_alpha = [](uint32_t num, bool upper) -> std::string {
                if (num == 0U) return "0";
                std::string res;
                constexpr uint32_t kAlphaBase = 26U;
                while (num > 0U) {
                    --num;
                    res.push_back(static_cast<char>((upper ? 'A' : 'a') + (num % kAlphaBase)));
                    num /= kAlphaBase;
                }
                std::reverse(res.begin(), res.end());
                return res;
            };
            std::string label;
            if (lst == GRAVITY_LIST_LOWER_ALPHA) label = format_alpha(ordinal, false);
            else if (lst == GRAVITY_LIST_UPPER_ALPHA) label = format_alpha(ordinal, true);
            else if (lst == GRAVITY_LIST_LOWER_ROMAN) label = format_roman(ordinal, false);
            else if (lst == GRAVITY_LIST_UPPER_ROMAN) label = format_roman(ordinal, true);
            else label = std::to_string(ordinal);
            label.append(".");
            list->text_storage.push_back(std::move(label));
            const std::string& stored = list->text_storage.back();
            constexpr float kListCharAdvanceRatio = 0.56F;
            constexpr float kListTextGapRatio = 0.45F;
            const float est_w = static_cast<float>(stored.size()) * fs * kListCharAdvanceRatio;
            const float tx = is_rtl_li
                                 ? (v.content_box.x + v.content_box.width + fs * kListTextGapRatio)
                                 : (v.content_box.x - fs * kListTextGapRatio - est_w);
            GravityPaintCommand mk{};
            mk.kind = GRAVITY_PAINT_DRAW_TEXT;
            mk.rect = GravityRect{tx, v.content_box.y, est_w, lh};
            mk.font_size_px = fs;
            mk.font_weight = v.style.font_weight;
            mk.color = v.style.color;
            mk.text = GravityStrSpan{stored.data(), stored.size()};
            mk.direction = static_cast<uint8_t>(v.style.direction);
            if (ext->font_family[0] != '\0') {
                mk.font_family = GravityStrSpan{ext->font_family, std::strlen(ext->font_family)};
            }
            mk.font_italic = ext->font_italic;
            mk.dom_node = v.dom_node;
            out_cmds.push_back(mk);
        }
    }
}

struct PaintTask {
    enum Kind : uint8_t {
        ENTER_CTX = 0,
        EMIT_CMDS = 1,
        POP_CLIP = 2,
        POP_CLIP_PATH = 3,
        POP_OPACITY = 4,
        POP_LAYER_FX = 5,
        POP_TRANSFORM = 6,
        POP_PRESERVE_3D = 7
    };
    Kind kind = ENTER_CTX;
    GravityBoxId box = GRAVITY_BOX_INVALID;
    std::vector<GravityPaintCommand> cmds;
};

bool is_paint_stack_control_op(GravityPaintOpKind k) noexcept {
    switch (k) {
        case GRAVITY_PAINT_PUSH_CLIP:
        case GRAVITY_PAINT_POP_CLIP:
        case GRAVITY_PAINT_PUSH_OPACITY:
        case GRAVITY_PAINT_POP_OPACITY:
        case GRAVITY_PAINT_PUSH_TRANSFORM:
        case GRAVITY_PAINT_POP_TRANSFORM:
        case GRAVITY_PAINT_PUSH_LAYER_FX:
        case GRAVITY_PAINT_POP_LAYER_FX:
        case GRAVITY_PAINT_PUSH_CLIP_PATH:
        case GRAVITY_PAINT_POP_CLIP_PATH:
        case GRAVITY_PAINT_PUSH_BACKDROP_FILTER:
        case GRAVITY_PAINT_PUSH_PRESERVE_3D:
        case GRAVITY_PAINT_POP_PRESERVE_3D:
            return true;
        default:
            return false;
    }
}

void emit_multicol_sliced_commands(const GravityLayoutTree* layout,
                                   GravityBoxId mc_box,
                                   const GravityMulticolProjectionView& mp,
                                   const std::vector<GravityPaintCommand>& strip_cmds,
                                   std::vector<GravityPaintCommand>& out_cmds) {
    if (strip_cmds.empty() || !mp.active || mp.page_block_size <= 0.0F) return;
    constexpr float kClipEps = 0.05F;
    constexpr uint32_t kMaxOverflowPages = 128U;
    float max_b_extent = static_cast<float>(mp.page_count) * mp.page_block_size;
    for (const GravityPaintCommand& c : strip_cmds) {
        if (is_paint_stack_control_op(c.kind) || c.rect.width <= 0.0F || c.rect.height <= 0.0F) {
            continue;
        }
        float b_end = 0.0F;
        if (!mp.is_vert) {
            b_end = (c.rect.y + c.rect.height) - mp.strip_origin_b;
        } else if (!mp.vert_rl) {
            b_end = (c.rect.x + c.rect.width) - mp.strip_origin_b;
        } else {
            b_end = mp.strip_origin_b - c.rect.x;
        }
        if (b_end > max_b_extent) max_b_extent = b_end;
    }

    for (uint32_t pi = 0U; pi < kMaxOverflowPages; ++pi) {
        float page_s = static_cast<float>(pi) * mp.page_block_size;
        float page_e = page_s + mp.page_block_size;
        gravity_layout_box_multicol_page_range(layout, mc_box, pi, &page_s, &page_e);
        if (pi >= mp.page_count && page_s >= max_b_extent - kClipEps) {
            break;
        }
        const float page_len = std::max(0.0F, std::min(mp.page_block_size, page_e - page_s));
        GravityRect col_clip{};
        float dx = 0.0F;
        float dy = 0.0F;
        if (!mp.is_vert) {
            const float x_k =
                mp.rtl ? (mp.content_rect.x + mp.content_rect.width -
                          static_cast<float>(pi + 1U) * mp.col_inline_size -
                          static_cast<float>(pi) * mp.col_gap)
                       : (mp.content_rect.x + static_cast<float>(pi) * (mp.col_inline_size + mp.col_gap));
            col_clip = GravityRect{x_k, mp.content_rect.y, mp.col_inline_size, page_len};
            dx = x_k - mp.content_rect.x;
            dy = -page_s;
        } else {
            const float y_k =
                mp.rtl ? (mp.content_rect.y + mp.content_rect.height -
                          static_cast<float>(pi + 1U) * mp.col_inline_size -
                          static_cast<float>(pi) * mp.col_gap)
                       : (mp.content_rect.y + static_cast<float>(pi) * (mp.col_inline_size + mp.col_gap));
            const float cx_k = mp.vert_rl ? (mp.content_rect.x + mp.content_rect.width - page_len)
                                          : mp.content_rect.x;
            col_clip = GravityRect{cx_k, y_k, page_len, mp.col_inline_size};
            dx = mp.vert_rl ? page_s : (-page_s);
            dy = y_k - mp.content_rect.y;
        }

        GravityPaintCommand pclip{};
        pclip.kind = GRAVITY_PAINT_PUSH_CLIP;
        pclip.rect = col_clip;
        out_cmds.push_back(pclip);

        for (const GravityPaintCommand& src_cmd : strip_cmds) {
            GravityPaintCommand tr = src_cmd;
            tr.rect.x += dx;
            tr.rect.y += dy;
            if (!is_paint_stack_control_op(tr.kind)) {
                const float pad =
                    (tr.kind == GRAVITY_PAINT_BOX_SHADOW)
                        ? (tr.box_shadow.blur_px + std::fabs(tr.box_shadow.spread_px) +
                           std::fabs(tr.box_shadow.offset_x_px) + std::fabs(tr.box_shadow.offset_y_px))
                        : 0.0F;
                if (tr.rect.width + 2.0F * pad <= 0.0F || tr.rect.height + 2.0F * pad <= 0.0F) {
                    continue;
                }
                const float x0 = tr.rect.x - pad;
                const float y0 = tr.rect.y - pad;
                const float x1 = tr.rect.x + tr.rect.width + pad;
                const float y1 = tr.rect.y + tr.rect.height + pad;
                if (x1 <= col_clip.x + kClipEps || x0 >= col_clip.x + col_clip.width - kClipEps ||
                    y1 <= col_clip.y + kClipEps || y0 >= col_clip.y + col_clip.height - kClipEps) {
                    continue;
                }
            }
            out_cmds.push_back(std::move(tr));
        }

        GravityPaintCommand popc{};
        popc.kind = GRAVITY_PAINT_POP_CLIP;
        out_cmds.push_back(popc);
    }
}

void run_paint_work_stack(const GravityLayoutTree* layout,
                          GravityDisplayList* list,
                          std::vector<PaintTask>&& initial_stack,
                          std::vector<GravityPaintCommand>& out_cmds) {
    struct ActiveClipRec {
        GravityPaintCommand push_cmd{};
        bool is_positioned_cb = false;
        bool is_css_clip = false;
    };
    struct HoistedCtx {
        int32_t z = 0;
        uint32_t order = 0U;
        GravityBoxId box = GRAVITY_BOX_INVALID;
        std::vector<GravityPaintCommand> inherited_clips;
    };
    struct PosGroup {
        size_t flow_buf = 0U;
        std::vector<size_t> float_bufs;
    };
    struct Layer0Slot {
        bool is_stacking = false;
        GravityBoxId box = GRAVITY_BOX_INVALID;
        size_t group_idx = 0U;
        GravityBoxId collapsed_border_tbl = GRAVITY_BOX_INVALID;
        std::vector<GravityPaintCommand> cmds;
    };
    struct ScanFrame {
        GravityBoxId box = GRAVITY_BOX_INVALID;
        uint8_t lane = 0U; /* 0 = ctx flow, 1 = ctx float, 2 = pos-group flow, 3 = pos-group float */
        size_t group_idx = ~static_cast<size_t>(0U);
        size_t buf_idx = 0U;
        size_t clip_depth = 0U;
        bool is_clip_pop = false;
        GravityBoxId collapsed_border_tbl = GRAVITY_BOX_INVALID;
    };

    auto push_single = [](std::vector<PaintTask>& stk, PaintTask::Kind k) {
        PaintTask t{};
        t.kind = k;
        stk.push_back(std::move(t));
    };

    auto append_overflow_scrollbar_cmds = [list](const GravityLayoutTree* lyt,
                                             const GravityLayoutBoxView& self_v,
                                             std::vector<GravityPaintCommand>& dst) {
        if (list == nullptr || !list->enable_scrollbar_chrome || self_v.parent == GRAVITY_BOX_INVALID) return;
        if (self_v.style.overflow_x != GRAVITY_OVERFLOW_SCROLL &&
            self_v.style.overflow_y != GRAVITY_OVERFLOW_SCROLL &&
            self_v.style.overflow_x != GRAVITY_OVERFLOW_AUTO &&
            self_v.style.overflow_y != GRAVITY_OVERFLOW_AUTO) {
            return;
        }
        const GravityRect pb = compute_padding_box(self_v);
        float max_r = pb.x + pb.width;
        float max_b = pb.y + pb.height;
        for (GravityBoxId ch = self_v.first_child; ch != GRAVITY_BOX_INVALID;) {
            GravityLayoutBoxView cv_ch{};
            if (!gravity_layout_get_box(lyt, ch, &cv_ch)) break;
            max_r = std::max(max_r, cv_ch.border_box.x + cv_ch.border_box.width + cv_ch.margin.right);
            max_b = std::max(max_b, cv_ch.border_box.y + cv_ch.border_box.height + cv_ch.margin.bottom);
            ch = cv_ch.next_sibling;
        }
        const bool need_v = (self_v.style.overflow_y == GRAVITY_OVERFLOW_SCROLL) ||
                            (self_v.style.overflow_y == GRAVITY_OVERFLOW_AUTO && max_b > pb.y + pb.height + 0.5F);
        const bool need_h = (self_v.style.overflow_x == GRAVITY_OVERFLOW_SCROLL) ||
                            (self_v.style.overflow_x == GRAVITY_OVERFLOW_AUTO && max_r > pb.x + pb.width + 0.5F);
        const float sb_t = static_cast<float>(GRAVITY_SCROLLBAR_THICKNESS_PX);
        const float min_th = static_cast<float>(GRAVITY_SCROLLBAR_MIN_THUMB_PX);
        if ((!need_v && !need_h) || pb.width <= sb_t || pb.height <= sb_t) return;
        constexpr GravityCssColor kTrackCol{232U, 232U, 232U, 220U};
        constexpr GravityCssColor kThumbCol{136U, 136U, 136U, 230U};
        if (need_v) {
            const float tr_h = std::max(0.0F, pb.height - (need_h ? sb_t : 0.0F));
            const GravityRect tr_rect{pb.x + pb.width - sb_t, pb.y, sb_t, tr_h};
            GravityPaintCommand tr_cmd{};
            tr_cmd.kind = GRAVITY_PAINT_FILL_RECT;
            tr_cmd.rect = tr_rect;
            tr_cmd.color = kTrackCol;
            dst.push_back(tr_cmd);
            const float content_h = std::max(tr_h, max_b - pb.y);
            const float th_h = std::clamp(tr_h * (tr_h / content_h), std::min(tr_h, min_th), tr_h);
            GravityPaintCommand th_cmd{};
            th_cmd.kind = GRAVITY_PAINT_FILL_RECT;
            th_cmd.rect = GravityRect{tr_rect.x + 1.0F, tr_rect.y, std::max(1.0F, sb_t - 2.0F), th_h};
            th_cmd.color = kThumbCol;
            dst.push_back(th_cmd);
        }
        if (need_h) {
            const float tr_w = std::max(0.0F, pb.width - (need_v ? sb_t : 0.0F));
            const GravityRect tr_rect{pb.x, pb.y + pb.height - sb_t, tr_w, sb_t};
            GravityPaintCommand tr_cmd{};
            tr_cmd.kind = GRAVITY_PAINT_FILL_RECT;
            tr_cmd.rect = tr_rect;
            tr_cmd.color = kTrackCol;
            dst.push_back(tr_cmd);
            const float content_w = std::max(tr_w, max_r - pb.x);
            const float th_w = std::clamp(tr_w * (tr_w / content_w), std::min(tr_w, min_th), tr_w);
            GravityPaintCommand th_cmd{};
            th_cmd.kind = GRAVITY_PAINT_FILL_RECT;
            th_cmd.rect = GravityRect{tr_rect.x, tr_rect.y + 1.0F, th_w, std::max(1.0F, sb_t - 2.0F)};
            th_cmd.color = kThumbCol;
            dst.push_back(th_cmd);
        }
    };

    std::vector<PaintTask> work_stack = std::move(initial_stack);
    while (!work_stack.empty()) {
        PaintTask task = std::move(work_stack.back());
        work_stack.pop_back();

        if (task.kind == PaintTask::EMIT_CMDS) {
            out_cmds.insert(out_cmds.end(), task.cmds.begin(), task.cmds.end());
            continue;
        }
        if (task.kind == PaintTask::POP_CLIP) {
            GravityPaintCommand c{}; c.kind = GRAVITY_PAINT_POP_CLIP; out_cmds.push_back(c); continue;
        }
        if (task.kind == PaintTask::POP_CLIP_PATH) {
            GravityPaintCommand c{}; c.kind = GRAVITY_PAINT_POP_CLIP_PATH; out_cmds.push_back(c); continue;
        }
        if (task.kind == PaintTask::POP_OPACITY) {
            GravityPaintCommand c{}; c.kind = GRAVITY_PAINT_POP_OPACITY; out_cmds.push_back(c); continue;
        }
        if (task.kind == PaintTask::POP_LAYER_FX) {
            GravityPaintCommand c{}; c.kind = GRAVITY_PAINT_POP_LAYER_FX; out_cmds.push_back(c); continue;
        }
        if (task.kind == PaintTask::POP_TRANSFORM) {
            GravityPaintCommand c{}; c.kind = GRAVITY_PAINT_POP_TRANSFORM; out_cmds.push_back(c); continue;
        }
        if (task.kind == PaintTask::POP_PRESERVE_3D) {
            GravityPaintCommand c{}; c.kind = GRAVITY_PAINT_POP_PRESERVE_3D; out_cmds.push_back(c); continue;
        }

        GravityLayoutBoxView v{};
        if (!gravity_layout_get_box(layout, task.box, &v) || v.kind == GRAVITY_BOX_NONE) {
            continue;
        }
        const GravityComputedStyleExt* ctx_ext = gravity_layout_box_style_ext(layout, task.box);
        GravityMulticolProjectionView mc_proj{};
        const bool is_mc_proj =
            gravity_layout_box_multicol_projection(layout, task.box, &mc_proj) && mc_proj.active;

        /* Inherited overflow clips when this stacking context was hoisted past non-stacking ancestors */
        for (const auto& cl : task.cmds) {
            out_cmds.push_back(cl);
        }
        const size_t inherited_clip_pops = task.cmds.size();

        const bool self_p3d = effective_preserve_3d(layout, v, ctx_ext);
        const bool par_p3d = parent_is_preserve_3d(layout, v);

        /* CSS Transforms 2 §5.1: resolve flat parent perspective + origin into absolute viewport coords. */
        float flat_parent_persp_px = 0.0F;
        float flat_parent_pox_abs = 0.0F;
        float flat_parent_poy_abs = 0.0F;
        if (!par_p3d && v.parent != GRAVITY_BOX_INVALID) {
            GravityLayoutBoxView pv{};
            const GravityComputedStyleExt* pext = gravity_layout_box_style_ext(layout, v.parent);
            if (pext != nullptr && pext->transform_3d.child_perspective_px > 0.0F &&
                gravity_layout_get_box(layout, v.parent, &pv)) {
                flat_parent_persp_px = pext->transform_3d.child_perspective_px;
                const float pox = pext->transform_3d.has_perspective_origin
                                      ? (pext->transform_3d.perspective_origin_x_pct * pv.border_box.width +
                                         pext->transform_3d.perspective_origin_x_px)
                                      : (pv.border_box.width * 0.5F);
                const float poy = pext->transform_3d.has_perspective_origin
                                      ? (pext->transform_3d.perspective_origin_y_pct * pv.border_box.height +
                                         pext->transform_3d.perspective_origin_y_px)
                                      : (pv.border_box.height * 0.5F);
                flat_parent_pox_abs = pv.border_box.x + pox;
                flat_parent_poy_abs = pv.border_box.y + poy;
            }
        }

        const bool pushed_preserve_3d = (self_p3d && !par_p3d);
        if (pushed_preserve_3d) {
            GravityPaintCommand p3{};
            p3.kind = GRAVITY_PAINT_PUSH_PRESERVE_3D;
            p3.rect = v.border_box;
            if (flat_parent_persp_px > 0.0F) {
                p3.transform_3d.child_perspective_px = flat_parent_persp_px;
                p3.transform_3d.has_perspective_origin = true;
                p3.transform_3d.perspective_origin_x_is_px = true;
                p3.transform_3d.perspective_origin_y_is_px = true;
                p3.transform_3d.perspective_origin_x_px = flat_parent_pox_abs;
                p3.transform_3d.perspective_origin_y_px = flat_parent_poy_abs;
            }
            p3.dom_node = v.dom_node;
            out_cmds.push_back(p3);
        }

        const bool svg_baked_transform =
            (v.pseudo_kind == GRAVITY_NODE_IMAGE_CONTENT &&
             find_node_image(list, v.dom_node, GRAVITY_NODE_IMAGE_CONTENT_BAKED_TRANSFORM) != nullptr);
        const bool transformable = is_transformable_box(v);
        const bool has_pct_xf = (ctx_ext != nullptr && ctx_ext->transform_3d.has_pct_translate);
        const bool self_backface_hidden = (ctx_ext != nullptr && ctx_ext->transform_3d.backface_hidden);
        const bool pushed_transform =
            !svg_baked_transform &&
            (par_p3d ||
             (transformable &&
              (v.style.transform.has_transform || self_p3d ||
               (ctx_ext != nullptr && (ctx_ext->transform_3d.has_3d || has_pct_xf || self_backface_hidden)))));
        if (pushed_transform) {
            GravityPaintCommand xf{};
            xf.kind = GRAVITY_PAINT_PUSH_TRANSFORM;
            xf.rect = v.border_box;
            if (transformable) {
                xf.transform = v.style.transform;
                xf.preserve_3d = self_p3d;
                xf.backface_hidden = self_backface_hidden;
            }
            if (transformable && ctx_ext != nullptr) {
                xf.transform_3d = ctx_ext->transform_3d;
                xf.transform_3d.preserve_3d = self_p3d;
                /* CSS Transforms 2 §9: own perspective applies only to children, NEVER to self. */
                if (!self_p3d) {
                    xf.transform_3d.child_perspective_px = 0.0F;
                    xf.transform_3d.has_perspective_origin = false;
                }
                /* Resolve own child_perspective origin to absolute viewport coords for preserve-3d children. */
                if (self_p3d && xf.transform_3d.child_perspective_px > 0.0F) {
                    const float pox = xf.transform_3d.has_perspective_origin
                                          ? (xf.transform_3d.perspective_origin_x_pct * v.border_box.width +
                                             xf.transform_3d.perspective_origin_x_px)
                                          : (v.border_box.width * 0.5F);
                    const float poy = xf.transform_3d.has_perspective_origin
                                          ? (xf.transform_3d.perspective_origin_y_pct * v.border_box.height +
                                             xf.transform_3d.perspective_origin_y_px)
                                          : (v.border_box.height * 0.5F);
                    xf.transform_3d.has_perspective_origin = true;
                    xf.transform_3d.perspective_origin_x_is_px = true;
                    xf.transform_3d.perspective_origin_y_is_px = true;
                    xf.transform_3d.perspective_origin_x_px = v.border_box.x + pox;
                    xf.transform_3d.perspective_origin_y_px = v.border_box.y + poy;
                    xf.transform_3d.perspective_origin_x_pct = 0.0F;
                    xf.transform_3d.perspective_origin_y_pct = 0.0F;
                }
                /* CSS Transforms 1 §9: resolve percentage translation components against box border-box. */
                if (has_pct_xf) {
                    const float bw = v.border_box.width;
                    const float bh = v.border_box.height;
                    if (xf.transform_3d.has_3d) {
                        constexpr size_t kMat4Dim = 4U;
                        constexpr size_t kMat4TxCol = 3U;
                        for (size_t r = 0U; r < kMat4Dim; ++r) {
                            xf.transform_3d.m[r * kMat4Dim + kMat4TxCol] +=
                                bw * ctx_ext->transform_3d.pct_w_col[r] +
                                bh * ctx_ext->transform_3d.pct_h_col[r];
                        }
                    } else {
                        if (!xf.transform.has_transform) {
                            xf.transform.has_transform = true;
                            xf.transform.a = 1.0F;
                            xf.transform.b = 0.0F;
                            xf.transform.c = 0.0F;
                            xf.transform.d = 1.0F;
                        }
                        xf.transform.tx += bw * ctx_ext->transform_3d.pct_w_col[0] +
                                           bh * ctx_ext->transform_3d.pct_h_col[0];
                        xf.transform.ty += bw * ctx_ext->transform_3d.pct_w_col[1] +
                                           bh * ctx_ext->transform_3d.pct_h_col[1];
                    }
                }
                if (ctx_ext->has_transform_origin) {
                    xf.has_transform_origin = true;
                    xf.transform_origin_x = ctx_ext->transform_origin_x_px +
                        v.border_box.width * ctx_ext->transform_origin_x_pct;
                    xf.transform_origin_y = ctx_ext->transform_origin_y_px +
                        v.border_box.height * ctx_ext->transform_origin_y_pct;
                }
            }
            if (!self_p3d && flat_parent_persp_px > 0.0F) {
                /* Deliver flat parent's perspective + absolute viewport origin to non-preserve-3d child. */
                xf.transform_3d.child_perspective_px = flat_parent_persp_px;
                xf.transform_3d.has_perspective_origin = true;
                xf.transform_3d.perspective_origin_x_is_px = true;
                xf.transform_3d.perspective_origin_y_is_px = true;
                xf.transform_3d.perspective_origin_x_px = flat_parent_pox_abs;
                xf.transform_3d.perspective_origin_y_px = flat_parent_poy_abs;
                xf.transform_3d.perspective_origin_x_pct = 0.0F;
                xf.transform_3d.perspective_origin_y_pct = 0.0F;
            }
            xf.dom_node = v.dom_node;
            out_cmds.push_back(xf);
        }

        /* CSS Masking 1 §5.1 / Filter Effects 1 §2: clip-path applies AFTER filtering/masking/opacity. */
        const bool pushed_clip_path =
            (ctx_ext != nullptr && ctx_ext->clip_path.kind != GRAVITY_CLIP_PATH_NONE);
        if (pushed_clip_path) {
            out_cmds.push_back(make_clip_path_command(v, ctx_ext->clip_path));
        }

        const bool pushed_layer_fx = has_layer_fx(ctx_ext);
        if (pushed_layer_fx) {
            constexpr size_t kMaskMetaSig0Idx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 5U;
            constexpr size_t kMaskMetaSig1Idx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 4U;
            constexpr size_t kMaskMetaRepXIdx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 3U;
            constexpr size_t kMaskMetaRepYIdx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 2U;
            constexpr size_t kMaskMetaFlagsIdx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 1U;
            constexpr char kMaskMetaSig0 = 'G';
            constexpr char kMaskMetaSig1 = 'M';
            constexpr uint8_t kMaskFlagSameSecondLayer = 1U << 0U;

            GravityPaintCommand fx{};
            fx.kind = GRAVITY_PAINT_PUSH_LAYER_FX;
            const GravityCssBoxArea mask_orig_area =
                (ctx_ext != nullptr && ctx_ext->has_mask_origin)
                    ? ctx_ext->mask_origin
                    : GRAVITY_BOX_AREA_BORDER_BOX;
            const GravityCssBoxArea mask_clip_area =
                (ctx_ext != nullptr && ctx_ext->has_mask_clip)
                    ? ctx_ext->mask_clip
                    : GRAVITY_BOX_AREA_BORDER_BOX;
            auto mask_box_rect = [&](GravityCssBoxArea a) noexcept -> GravityRect {
                if (a == GRAVITY_BOX_AREA_PADDING_BOX) return compute_padding_box(v);
                if (a == GRAVITY_BOX_AREA_CONTENT_BOX || a == GRAVITY_BOX_AREA_FILL_BOX) return v.content_box;
                return v.border_box;
            };
            fx.rect = mask_box_rect(mask_orig_area);
            fx.radii = v.style.border_radius;
            fx.blend_mode = (ctx_ext != nullptr) ? ctx_ext->mix_blend_mode : GRAVITY_BLEND_NORMAL;
            if (ctx_ext != nullptr) {
                fx.filter = ctx_ext->filter;
                fx.has_mask = ctx_ext->has_mask_gradient;
                fx.mask_gradient = ctx_ext->mask_gradient;
                fx.mask_repeat = ctx_ext->mask_repeat;
                fx.mask_size_kind = ctx_ext->mask_size_kind;
                fx.mask_pos_x_pct = ctx_ext->mask_pos_x_pct;
                fx.mask_pos_y_pct = ctx_ext->mask_pos_y_pct;
                fx.mask_pos_x_px = ctx_ext->mask_pos_x_px;
                fx.mask_pos_y_px = ctx_ext->mask_pos_y_px;
                fx.mask_pos_x_is_px = ctx_ext->mask_pos_x_is_px;
                fx.mask_pos_y_is_px = ctx_ext->mask_pos_y_is_px;
                fx.mask_size_w = ctx_ext->mask_size_w;
                fx.mask_size_h = ctx_ext->mask_size_h;
                fx.mask_mode = ctx_ext->mask_mode;
                fx.mask_composite = ctx_ext->mask_composite;
                fx.has_mask_origin = ctx_ext->has_mask_origin;
                fx.mask_origin = mask_orig_area;
                fx.has_mask_clip = ctx_ext->has_mask_clip;
                fx.mask_clip = mask_clip_area;
                if (mask_clip_area != GRAVITY_BOX_AREA_NO_CLIP) {
                    const GravityRect mcl_r = mask_box_rect(mask_clip_area);
                    /* Store mask-clip bounds (y0, x1, y1, x0) in unused border_widths of PUSH_LAYER_FX. */
                    fx.border_widths = GravityEdgeSizes{
                        mcl_r.y, mcl_r.x + mcl_r.width, mcl_r.y + mcl_r.height, mcl_r.x};
                }
                if (ctx_ext->mask_image_url[kMaskMetaSig0Idx] == kMaskMetaSig0 &&
                    ctx_ext->mask_image_url[kMaskMetaSig1Idx] == kMaskMetaSig1) {
                    fx.bg_repeat_x = static_cast<GravityCssBgRepeatAxis>(
                        static_cast<uint8_t>(ctx_ext->mask_image_url[kMaskMetaRepXIdx]));
                    fx.bg_repeat_y = static_cast<GravityCssBgRepeatAxis>(
                        static_cast<uint8_t>(ctx_ext->mask_image_url[kMaskMetaRepYIdx]));
                    const uint8_t mflags = static_cast<uint8_t>(ctx_ext->mask_image_url[kMaskMetaFlagsIdx]);
                    fx.gradient_repeating = ((mflags & kMaskFlagSameSecondLayer) != 0U);
                }
            }
            const GravityNodeId mask_node =
                (v.pseudo_kind != 0U) ? v.pseudo_host_node : v.dom_node;
            const uint8_t mask_role =
                (v.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE))
                    ? static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE_MASK)
                    : (v.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER))
                          ? static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER_MASK)
                          : static_cast<uint8_t>(GRAVITY_NODE_IMAGE_MASK);
            if (const StoredNodeImage* mimg = find_node_image(list, mask_node, mask_role)) {
                fx.has_mask = true;
                fx.mask_rgba = mimg->rgba.data();
                fx.mask_width = mimg->width;
                fx.mask_height = mimg->height;
            }
            fx.dom_node = v.dom_node;
            out_cmds.push_back(fx);
        }

        const bool pushed_opacity = (v.style.opacity < 1.0F);
        if (pushed_opacity) {
            GravityPaintCommand op{};
            op.kind = GRAVITY_PAINT_PUSH_OPACITY;
            op.rect = v.border_box;
            op.opacity = v.style.opacity;
            op.dom_node = v.dom_node;
            out_cmds.push_back(op);
        }

        bool ctx_has_captions = false;
        const GravityLayoutBoxView self_v = effective_self_paint_view(layout, v, &ctx_has_captions);
        if (ctx_ext != nullptr && is_filter_active(ctx_ext->backdrop_filter) &&
            self_v.border_box.width > 0.0F && self_v.border_box.height > 0.0F) {
            GravityPaintCommand bf{};
            bf.kind = GRAVITY_PAINT_PUSH_BACKDROP_FILTER;
            bf.rect = self_v.border_box;
            bf.radii = self_v.style.border_radius;
            bf.filter = ctx_ext->backdrop_filter;
            bf.filter.blur_px = std::min(bf.filter.blur_px,
                                         static_cast<float>(GRAVITY_CSS_BACKDROP_MAX_BLUR_PX));
            bf.dom_node = self_v.dom_node;
            out_cmds.push_back(bf);
        }
        emit_box_self_paint(layout, task.box, self_v, ctx_ext, list, out_cmds);

        /* CSS Compositing 1 §3.1.1: isolate root stacking context when descendants use mix-blend-mode
           so non-root blends operate on a transparent group backdrop before compositing over white. */
        const bool pushed_root_isolation =
            (!pushed_layer_fx && v.parent == GRAVITY_BOX_INVALID &&
             subtree_has_mix_blend_mode(layout, task.box));
        if (pushed_root_isolation) {
            GravityPaintCommand iso{};
            iso.kind = GRAVITY_PAINT_PUSH_LAYER_FX;
            float vw = 0.0F, vh = 0.0F;
            if (gravity_layout_viewport_size(layout, &vw, &vh) && vw > 0.0F && vh > 0.0F) {
                iso.rect = GravityRect{0.0F, 0.0F, vw, vh};
            } else {
                iso.rect = v.border_box;
            }
            iso.blend_mode = GRAVITY_BLEND_NORMAL;
            iso.filter.brightness = 1.0F;
            iso.filter.contrast = 1.0F;
            iso.filter.opacity = 1.0F;
            iso.dom_node = v.dom_node;
            out_cmds.push_back(iso);
        }

        GravityPaintCommand ctx_clip_cmd{};
        const bool want_clip =
            build_overflow_clip_command(layout, task.box, self_v, ctx_ext, list, pushed_transform, ctx_clip_cmd);
        const bool defer_table_clip_to_lane = (want_clip && ctx_has_captions && v.parent != GRAVITY_BOX_INVALID);
        const bool pushed_clip = want_clip && !defer_table_clip_to_lane;
        GravityPaintCommand table_clip_cmd{};
        if (want_clip) {
            if (pushed_clip) {
                out_cmds.push_back(ctx_clip_cmd);
            } else {
                table_clip_cmd = ctx_clip_cmd;
            }
        }

        /* Collect non-stacking subtree of task.box in single iterative pass */
        std::vector<HoistedCtx> neg_z;
        std::vector<std::vector<GravityPaintCommand>> lane_bufs;
        lane_bufs.emplace_back(); /* Index 0: flow_cmds */
        std::vector<size_t> float_bufs;
        std::vector<PosGroup> pos_groups;
        std::vector<Layer0Slot> layer0_slots;
        std::vector<HoistedCtx> pos_z;
        std::vector<ActiveClipRec> clip_recs;

        auto filter_clips_for_position = [&](GravityCssPosition pos) {
            std::vector<GravityPaintCommand> res;
            if (pos == GRAVITY_POSITION_FIXED) {
                /* CSS Masking 1 §8: legacy clip: rect(...) still clips fixed-position descendants. */
                for (size_t ci = 0U; ci < clip_recs.size(); ++ci) {
                    if (clip_recs[ci].is_css_clip) {
                        res.push_back(clip_recs[ci].push_cmd);
                    }
                }
                return res;
            }
            size_t start_idx = 0U;
            if (pos == GRAVITY_POSITION_ABSOLUTE) {
                for (size_t ci = clip_recs.size(); ci > 0U; --ci) {
                    if (clip_recs[ci - 1U].is_positioned_cb) {
                        start_idx = ci - 1U;
                        break;
                    }
                }
                if (start_idx == 0U && !clip_recs.empty() && !clip_recs[0].is_positioned_cb) {
                    start_idx = clip_recs.size();
                }
            }
            for (size_t ci = 0U; ci < clip_recs.size(); ++ci) {
                if (ci >= start_idx || clip_recs[ci].is_css_clip) {
                    res.push_back(clip_recs[ci].push_cmd);
                }
            }
            return res;
        };

        std::vector<GravityBoxId> ctx_grid_children;
        std::vector<GravityBoxId> ctx_cap_children;
        for (GravityBoxId ch = v.first_child; ch != GRAVITY_BOX_INVALID;) {
            GravityLayoutBoxView cv{};
            if (!gravity_layout_get_box(layout, ch, &cv)) break;
            if (defer_table_clip_to_lane && cv.style.display == GRAVITY_DISPLAY_TABLE_CAPTION) {
                ctx_cap_children.push_back(ch);
            } else {
                ctx_grid_children.push_back(ch);
            }
            ch = cv.next_sibling;
        }
        sort_paint_children_by_order(layout, v.kind, ctx_grid_children);

        std::vector<ScanFrame> scan;
        if (defer_table_clip_to_lane) {
            lane_bufs[0].push_back(table_clip_cmd);
            clip_recs.push_back(ActiveClipRec{table_clip_cmd, true, false});
            for (size_t i = ctx_cap_children.size(); i > 0U; --i) {
                scan.push_back(ScanFrame{ctx_cap_children[i - 1U], 0U, ~static_cast<size_t>(0U), 0U, 0U, false});
            }
            scan.push_back(ScanFrame{GRAVITY_BOX_INVALID, 0U, ~static_cast<size_t>(0U), 0U, 0U, true});
            for (size_t i = ctx_grid_children.size(); i > 0U; --i) {
                scan.push_back(
                    ScanFrame{ctx_grid_children[i - 1U], 0U, ~static_cast<size_t>(0U), 0U, clip_recs.size(), false});
            }
        } else {
            for (size_t i = ctx_grid_children.size(); i > 0U; --i) {
                scan.push_back(
                    ScanFrame{ctx_grid_children[i - 1U], 0U, ~static_cast<size_t>(0U), 0U, 0U, false});
            }
        }

        uint32_t seq = 0U;
        while (!scan.empty()) {
            const ScanFrame fr = scan.back();
            scan.pop_back();
            if (fr.collapsed_border_tbl != GRAVITY_BOX_INVALID) {
                while (clip_recs.size() > fr.clip_depth) {
                    clip_recs.pop_back();
                }
                Layer0Slot cb_slot{};
                cb_slot.collapsed_border_tbl = fr.collapsed_border_tbl;
                cb_slot.cmds = filter_clips_for_position(GRAVITY_POSITION_STATIC);
                layer0_slots.push_back(std::move(cb_slot));
                continue;
            }
            if (fr.is_clip_pop) {
                GravityPaintCommand popc{};
                popc.kind = GRAVITY_PAINT_POP_CLIP;
                lane_bufs[fr.buf_idx].push_back(popc);
                if (fr.box != GRAVITY_BOX_INVALID) {
                    GravityLayoutBoxView sbv{};
                    if (gravity_layout_get_box(layout, fr.box, &sbv)) {
                        append_overflow_scrollbar_cmds(layout, sbv, lane_bufs[fr.buf_idx]);
                    }
                }
                continue;
            }
            while (clip_recs.size() > fr.clip_depth) {
                clip_recs.pop_back();
            }

            GravityLayoutBoxView cv{};
            if (!gravity_layout_get_box(layout, fr.box, &cv) || cv.kind == GRAVITY_BOX_NONE) {
                continue;
            }
            const GravityComputedStyleExt* cext = gravity_layout_box_style_ext(layout, fr.box);
            const uint32_t my_seq = ++seq;
            GravityMulticolProjectionView dummy_mc{};
            const bool child_is_mc =
                gravity_layout_box_multicol_projection(layout, fr.box, &dummy_mc) && dummy_mc.active;

            if (is_stacking_context(layout, fr.box, cv, cext) || child_is_mc) {
                auto inherited = filter_clips_for_position(cv.style.position);
                /* CSS 2.1 §9.9.1 & Flexbox/Grid: z-index applies only to positioned boxes or flex/grid items. */
                bool z_applies = (cv.style.position != GRAVITY_POSITION_STATIC);
                if (!z_applies && cv.parent != GRAVITY_BOX_INVALID) {
                    GravityLayoutBoxView cpv{};
                    if (gravity_layout_get_box(layout, cv.parent, &cpv) &&
                        (cpv.kind == GRAVITY_BOX_FLEX || cpv.kind == GRAVITY_BOX_GRID)) {
                        z_applies = true;
                    }
                }
                if (z_applies && cv.style.has_z_index && cv.style.z_index < 0) {
                    neg_z.push_back(HoistedCtx{cv.style.z_index, my_seq, fr.box, std::move(inherited)});
                } else if (z_applies && cv.style.has_z_index && cv.style.z_index > 0) {
                    pos_z.push_back(HoistedCtx{cv.style.z_index, my_seq, fr.box, std::move(inherited)});
                } else {
                    Layer0Slot slot{};
                    slot.is_stacking = true;
                    slot.box = fr.box;
                    slot.cmds = std::move(inherited);
                    layer0_slots.push_back(std::move(slot));
                }
                continue;
            }

            uint8_t next_lane = fr.lane;
            size_t next_group = fr.group_idx;
            size_t next_buf = fr.buf_idx;
            bool opened_separate_buf = false;
            bool opened_pos_group = false;
            size_t opened_clip_count = 0U;

            if (cv.style.position != GRAVITY_POSITION_STATIC) {
                next_lane = 2U;
                opened_separate_buf = true;
                opened_pos_group = true;
            } else if ((fr.lane == 0U || fr.lane == 2U) && cv.style.float_mode != GRAVITY_FLOAT_NONE) {
                next_lane = (fr.lane == 0U) ? 1U : 3U;
                opened_separate_buf = true;
            }

            if (opened_separate_buf) {
                next_buf = lane_bufs.size();
                lane_bufs.emplace_back();
                const auto enclosing = filter_clips_for_position(cv.style.position);
                opened_clip_count = enclosing.size();
                for (const auto& ec : enclosing) {
                    lane_bufs[next_buf].push_back(ec);
                }
                if (opened_pos_group) {
                    next_group = pos_groups.size();
                    pos_groups.push_back(PosGroup{next_buf, {}});
                    Layer0Slot slot{};
                    slot.is_stacking = false;
                    slot.group_idx = next_group;
                    layer0_slots.push_back(std::move(slot));
                } else if (next_lane == 1U) {
                    float_bufs.push_back(next_buf);
                } else {
                    pos_groups[next_group].float_bufs.push_back(next_buf);
                }
            }

            bool cv_has_captions = false;
            const GravityLayoutBoxView cv_paint = effective_self_paint_view(layout, cv, &cv_has_captions);
            const size_t pre_clip_depth = clip_recs.size();
            const bool has_legacy_clip = is_legacy_non_stacking_clip(cext);
            if (has_legacy_clip) {
                const GravityRect& bb = cv_paint.border_box;
                const GravityCssClipPath& lcp = cext->clip_path;
                const float ct = lcp.poly_xy[0] * bb.height + lcp.poly_xy[1];
                const float cr = lcp.poly_xy[2] * bb.width + lcp.poly_xy[3];
                const float cb = lcp.poly_xy[4] * bb.height + lcp.poly_xy[5];
                const float cl_off = lcp.poly_xy[6] * bb.width + lcp.poly_xy[7];
                GravityPaintCommand lcl{};
                lcl.kind = GRAVITY_PAINT_PUSH_CLIP;
                lcl.rect = GravityRect{bb.x + cl_off, bb.y + ct,
                                       std::max(0.0F, bb.width - cl_off - cr),
                                       std::max(0.0F, bb.height - ct - cb)};
                lcl.dom_node = cv.dom_node;
                lane_bufs[next_buf].push_back(lcl);
                clip_recs.push_back(ActiveClipRec{lcl, cv.style.position != GRAVITY_POSITION_STATIC, true});
                ScanFrame lpop{};
                lpop.is_clip_pop = true;
                lpop.buf_idx = next_buf;
                scan.push_back(lpop);
            }
            emit_box_self_paint(layout, fr.box, cv_paint, cext, list, lane_bufs[next_buf]);

            if (opened_separate_buf) {
                for (size_t k = 0U; k < opened_clip_count; ++k) {
                    ScanFrame pop_f{};
                    pop_f.is_clip_pop = true;
                    pop_f.buf_idx = next_buf;
                    scan.push_back(pop_f);
                }
            }
            GravityPaintCommand cl{};
            const bool child_clips =
                build_overflow_clip_command(layout, fr.box, cv_paint, cext, list, false, cl);
            if (child_clips) {
                lane_bufs[next_buf].push_back(cl);
                clip_recs.push_back(ActiveClipRec{cl, cv.style.position != GRAVITY_POSITION_STATIC, false});

                if (!cv_has_captions) {
                    ScanFrame pop_f{};
                    pop_f.box = fr.box;
                    pop_f.is_clip_pop = true;
                    pop_f.buf_idx = next_buf;
                    scan.push_back(pop_f);
                }
            }
            const size_t next_clip_depth = clip_recs.size();

            std::vector<GravityBoxId> grandchildren;
            std::vector<GravityBoxId> cap_grandchildren;
            for (GravityBoxId gch = cv.first_child; gch != GRAVITY_BOX_INVALID;) {
                GravityLayoutBoxView gcv{};
                if (!gravity_layout_get_box(layout, gch, &gcv)) break;
                if (child_clips && cv_has_captions && gcv.style.display == GRAVITY_DISPLAY_TABLE_CAPTION) {
                    cap_grandchildren.push_back(gch);
                } else {
                    grandchildren.push_back(gch);
                }
                gch = gcv.next_sibling;
            }
            sort_paint_children_by_order(layout, cv.kind, grandchildren);
            if (child_clips && cv_has_captions) {
                for (size_t i = cap_grandchildren.size(); i > 0U; --i) {
                    scan.push_back(ScanFrame{cap_grandchildren[i - 1U], next_lane, next_group, next_buf,
                                             pre_clip_depth, false});
                }
                ScanFrame pop_f{};
                pop_f.is_clip_pop = true;
                pop_f.buf_idx = next_buf;
                scan.push_back(pop_f);
            }
            if (cv.kind == GRAVITY_BOX_TABLE &&
                cv.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE &&
                has_collapsed_table_segs(layout, fr.box)) {
                ScanFrame cb_emit{};
                cb_emit.buf_idx = next_buf;
                cb_emit.clip_depth = next_clip_depth;
                cb_emit.collapsed_border_tbl = fr.box;
                scan.push_back(cb_emit);
            }
            for (size_t i = grandchildren.size(); i > 0U; --i) {
                scan.push_back(ScanFrame{grandchildren[i - 1U], next_lane, next_group, next_buf,
                                         next_clip_depth, false});
            }
        }

        auto cmp_z_desc = [](const HoistedCtx& a, const HoistedCtx& b) {
            if (a.z != b.z) return a.z > b.z;
            return a.order > b.order;
        };
        std::stable_sort(neg_z.begin(), neg_z.end(), cmp_z_desc);
        std::stable_sort(pos_z.begin(), pos_z.end(), cmp_z_desc);

        /* Schedule cleanup pops & Appendix E child painting onto LIFO work stack (reversed order!) */
        for (size_t i = 0U; i < inherited_clip_pops; ++i) {
            push_single(work_stack, PaintTask::POP_CLIP);
        }
        if (pushed_preserve_3d) push_single(work_stack, PaintTask::POP_PRESERVE_3D);
        if (pushed_transform) push_single(work_stack, PaintTask::POP_TRANSFORM);
        if (pushed_clip_path) push_single(work_stack, PaintTask::POP_CLIP_PATH);
        if (pushed_layer_fx) push_single(work_stack, PaintTask::POP_LAYER_FX);
        if (pushed_opacity) push_single(work_stack, PaintTask::POP_OPACITY);
        if (pushed_root_isolation) push_single(work_stack, PaintTask::POP_LAYER_FX);
        if (pushed_clip) {
            PaintTask sb_task{};
            sb_task.kind = PaintTask::EMIT_CMDS;
            append_overflow_scrollbar_cmds(layout, self_v, sb_task.cmds);
            if (!sb_task.cmds.empty()) work_stack.push_back(std::move(sb_task));
        }
        if (pushed_clip) push_single(work_stack, PaintTask::POP_CLIP);

        std::vector<PaintTask> interior_tasks;
        std::vector<PaintTask>& target_stk = is_mc_proj ? interior_tasks : work_stack;

        for (auto& pz : pos_z) {
            PaintTask pt{};
            pt.kind = PaintTask::ENTER_CTX;
            pt.box = pz.box;
            pt.cmds = std::move(pz.inherited_clips);
            target_stk.push_back(std::move(pt));
        }
        if (v.kind == GRAVITY_BOX_TABLE &&
            v.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE &&
            has_collapsed_table_segs(layout, task.box)) {
            PaintTask pt{};
            pt.kind = PaintTask::EMIT_CMDS;
            emit_collapsed_table_border_segs(layout, task.box, pt.cmds);
            if (!pt.cmds.empty()) target_stk.push_back(std::move(pt));
        }
        for (size_t li = layer0_slots.size(); li > 0U; --li) {
            auto& sl = layer0_slots[li - 1U];
            if (sl.is_stacking) {
                PaintTask pt{};
                pt.kind = PaintTask::ENTER_CTX;
                pt.box = sl.box;
                pt.cmds = std::move(sl.cmds);
                target_stk.push_back(std::move(pt));
            } else if (sl.collapsed_border_tbl != GRAVITY_BOX_INVALID) {
                for (size_t ci = 0U; ci < sl.cmds.size(); ++ci) {
                    push_single(target_stk, PaintTask::POP_CLIP);
                }
                PaintTask pt{};
                pt.kind = PaintTask::EMIT_CMDS;
                emit_collapsed_table_border_segs(layout, sl.collapsed_border_tbl, pt.cmds);
                if (!pt.cmds.empty()) target_stk.push_back(std::move(pt));
                if (!sl.cmds.empty()) {
                    PaintTask cp_t{};
                    cp_t.kind = PaintTask::EMIT_CMDS;
                    cp_t.cmds = std::move(sl.cmds);
                    target_stk.push_back(std::move(cp_t));
                }
            } else {
                const PosGroup& pg = pos_groups[sl.group_idx];
                for (size_t fi = pg.float_bufs.size(); fi > 0U; --fi) {
                    const size_t fbuf = pg.float_bufs[fi - 1U];
                    if (!lane_bufs[fbuf].empty()) {
                        PaintTask pt{};
                        pt.kind = PaintTask::EMIT_CMDS;
                        pt.cmds = std::move(lane_bufs[fbuf]);
                        target_stk.push_back(std::move(pt));
                    }
                }
                if (!lane_bufs[pg.flow_buf].empty()) {
                    PaintTask pt{};
                    pt.kind = PaintTask::EMIT_CMDS;
                    pt.cmds = std::move(lane_bufs[pg.flow_buf]);
                    target_stk.push_back(std::move(pt));
                }
            }
        }
        for (size_t fi = float_bufs.size(); fi > 0U; --fi) {
            PaintTask pt{};
            pt.kind = PaintTask::EMIT_CMDS;
            pt.cmds = std::move(lane_bufs[float_bufs[fi - 1U]]);
            target_stk.push_back(std::move(pt));
        }
        if (!lane_bufs[0].empty()) {
            PaintTask pt{};
            pt.kind = PaintTask::EMIT_CMDS;
            pt.cmds = std::move(lane_bufs[0]);
            target_stk.push_back(std::move(pt));
        }
        for (auto& nz : neg_z) {
            PaintTask pt{};
            pt.kind = PaintTask::ENTER_CTX;
            pt.box = nz.box;
            pt.cmds = std::move(nz.inherited_clips);
            target_stk.push_back(std::move(pt));
        }

        if (is_mc_proj) {
            std::vector<GravityPaintCommand> strip_cmds;
            run_paint_work_stack(layout, list, std::move(interior_tasks), strip_cmds);
            emit_multicol_sliced_commands(layout, task.box, mc_proj, strip_cmds, out_cmds);
        }
    }
}

void collect_paint_tree(const GravityLayoutTree* layout,
                        GravityBoxId root_box,
                        GravityDisplayList* list) {
    if (root_box == GRAVITY_BOX_INVALID || list == nullptr) return;
    std::vector<PaintTask> init_stack;
    PaintTask init{};
    init.kind = PaintTask::ENTER_CTX;
    init.box = root_box;
    init_stack.push_back(std::move(init));
    run_paint_work_stack(layout, list, std::move(init_stack), list->commands);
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

GravityStatus gravity_paint_build_display_list_chrome(const GravityLayoutTree* layout,
                                                      const GravityNodeImageBinding* images,
                                                      size_t image_count,
                                                      bool enable_scrollbar_chrome,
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
    list->enable_scrollbar_chrome = enable_scrollbar_chrome;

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
        st.pseudo_kind = b.pseudo_kind;
        st.width = b.width;
        st.height = b.height;
        st.rgba.assign(b.rgba, b.rgba + need);
        list->images.push_back(std::move(st));
    }

    const GravityBoxId root = gravity_layout_root_box(layout);
    if (root != GRAVITY_BOX_INVALID) {
        list->propagated_overflow_box = detect_propagated_overflow_box(layout, root, list);
        emit_propagated_canvas_background(layout, root, list);
        collect_paint_tree(layout, root, list);
    }
    /* Coalesce horizontally adjacent solid text-run backgrounds (e.g. split BiDi ::first-line runs)
     * before pixel snapping so shared fractional boundaries do not introduce Porter-Duff alpha seams. */
    {
        constexpr float kBgMergeEps = 0.05F;
        auto is_zero_radii = [](const GravityCssCornerRadii& r) noexcept -> bool {
            return r.top_left == 0.0F && r.top_right == 0.0F &&
                   r.bottom_right == 0.0F && r.bottom_left == 0.0F;
        };
        auto same_color = [](GravityCssColor a, GravityCssColor b) noexcept -> bool {
            return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
        };
        auto is_inline_text_overlay_cmd = [](GravityPaintOpKind k) noexcept -> bool {
            return k == GRAVITY_PAINT_DRAW_TEXT || k == GRAVITY_PAINT_TEXT_SHADOW ||
                   k == GRAVITY_PAINT_TEXT_DECORATION;
        };
        std::vector<bool> erased(list->commands.size(), false);
        for (size_t i = 0U; i < list->commands.size(); ++i) {
            if (erased[i]) continue;
            GravityPaintCommand& a = list->commands[i];
            if (a.kind != GRAVITY_PAINT_FILL_RECT || !is_zero_radii(a.radii)) continue;
            for (size_t j = i + 1U; j < list->commands.size(); ++j) {
                if (erased[j]) continue;
                const GravityPaintCommand& b = list->commands[j];
                if (b.kind == GRAVITY_PAINT_FILL_RECT) {
                    if (!is_zero_radii(b.radii) || !same_color(a.color, b.color) ||
                        std::fabs(a.rect.y - b.rect.y) > kBgMergeEps ||
                        std::fabs(a.rect.height - b.rect.height) > kBgMergeEps) {
                        break;
                    }
                    const float ax0 = a.rect.x;
                    const float ax1 = a.rect.x + a.rect.width;
                    const float bx0 = b.rect.x;
                    const float bx1 = b.rect.x + b.rect.width;
                    const bool contiguous_edges =
                        std::fabs(bx0 - ax1) <= kBgMergeEps || std::fabs(ax0 - bx1) <= kBgMergeEps;
                    if ((a.dom_node == b.dom_node && bx0 <= ax1 + kBgMergeEps && ax0 <= bx1 + kBgMergeEps) ||
                        contiguous_edges) {
                        const float mx0 = std::min(ax0, bx0);
                        const float mx1 = std::max(ax1, bx1);
                        a.rect.x = mx0;
                        a.rect.width = mx1 - mx0;
                        erased[j] = true;
                        continue;
                    }
                    break;
                }
                if (!is_inline_text_overlay_cmd(b.kind)) break;
            }
        }
        size_t keep_idx = 0U;
        for (size_t i = 0U; i < list->commands.size(); ++i) {
            if (!erased[i]) {
                if (keep_idx != i) list->commands[keep_idx] = list->commands[i];
                ++keep_idx;
            }
        }
        list->commands.resize(keep_idx);
    }
    if (gravity_layout_pixel_snap(layout)) {
        auto snap_thick_edge = [](float& side_bw, float outer_min, float outer_max,
                                  float snapped_min, float snapped_max, bool from_min) noexcept {
            if (side_bw <= 1.0F || std::fabs(side_bw - std::round(side_bw)) <= 0.01F) return;
            const float snapped_span = std::max(0.0F, snapped_max - snapped_min);
            if (snapped_span <= 0.0F) return;
            if (from_min) {
                const float inner = std::round(outer_min + side_bw);
                side_bw = std::clamp(inner - snapped_min, 1.0F, snapped_span);
            } else {
                const float inner = std::round(outer_max - side_bw);
                side_bw = std::clamp(snapped_max - inner, 1.0F, snapped_span);
            }
        };
        for (GravityPaintCommand& cmd : list->commands) {
            if (cmd.kind == GRAVITY_PAINT_STROKE_BORDER) {
                const GravityRect orig = cmd.rect;
                const GravityRect sn = snap_rect_edges(orig);
                snap_thick_edge(cmd.border_widths.top, orig.y, orig.y + orig.height, sn.y, sn.y + sn.height, true);
                snap_thick_edge(cmd.border_widths.bottom, orig.y, orig.y + orig.height, sn.y, sn.y + sn.height, false);
                snap_thick_edge(cmd.border_widths.left, orig.x, orig.x + orig.width, sn.x, sn.x + sn.width, true);
                snap_thick_edge(cmd.border_widths.right, orig.x, orig.x + orig.width, sn.x, sn.x + sn.width, false);
                cmd.rect = sn;
            } else if (cmd.kind == GRAVITY_PAINT_FILL_RECT ||
                       cmd.kind == GRAVITY_PAINT_BOX_SHADOW ||
                       cmd.kind == GRAVITY_PAINT_DRAW_IMAGE || cmd.kind == GRAVITY_PAINT_PUSH_CLIP ||
                       cmd.kind == GRAVITY_PAINT_LINEAR_GRADIENT ||
                       cmd.kind == GRAVITY_PAINT_RADIAL_GRADIENT ||
                       cmd.kind == GRAVITY_PAINT_CONIC_GRADIENT) {
                cmd.rect = snap_rect_edges(cmd.rect);
            } else if (cmd.kind == GRAVITY_PAINT_DRAW_TEXT) {
                cmd.rect.y = std::round(cmd.rect.y);
            }
        }
    }
    *out_list = list;
    return GRAVITY_OK;
}

GravityStatus gravity_paint_build_display_list_ex(const GravityLayoutTree* layout,
                                                  const GravityNodeImageBinding* images,
                                                  size_t image_count,
                                                  const GravityAllocator* allocator,
                                                  GravityDisplayList** out_list) {
    return gravity_paint_build_display_list_chrome(
        layout, images, image_count, false, allocator, out_list);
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
