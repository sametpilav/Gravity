#include "gravity/paint/paint.h"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>

struct GravityFramebuffer {
    const GravityAllocator* allocator = nullptr;
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
};

namespace {

constexpr size_t kRgbaBytesPerPixel = 4U;
constexpr size_t kRgbBytesPerPixel = 3U;
constexpr float kHalf = 0.5F;
constexpr float kAaWidth = 0.75F;
constexpr float kBitmapCols = 5.0F;
constexpr float kBitmapRows = 7.0F;
constexpr float kPiFloat = 3.14159265358979323846F;
constexpr float kHalfCircleDegFloat = 180.0F;
constexpr float kAlphaEps = 1e-6F;
constexpr float kDetEps = 1e-6F;
constexpr float kDashPeriodMult = 4.0F;
constexpr float kDashDutyMult = 2.5F;
constexpr float kDotPeriodMult = 2.0F;
constexpr float kDoubleThird = 1.0F / 3.0F;
constexpr float kSpaceWidthScale = 0.85F;

struct PixelSurface {
    uint8_t* rgba = nullptr;
    uint32_t width = 0U;
    uint32_t height = 0U;
};

struct CompositorLayer {
    enum class Kind { Opacity, Transform };
    Kind kind = Kind::Opacity;
    float opacity = 1.0F;
    GravityCssTransform2D transform{};
    GravityRect origin_rect{};
    std::vector<uint8_t> offscreen;
};

std::array<uint8_t, 7> glyph_rows_for_char(uint8_t ch) noexcept {
    if (ch >= 'a' && ch <= 'z') ch = static_cast<uint8_t>(ch - ('a' - 'A'));
    switch (ch) {
        case ' ': return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        case 'A': return {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
        case 'B': return {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};
        case 'C': return {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
        case 'D': return {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C};
        case 'E': return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
        case 'F': return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
        case 'G': return {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F};
        case 'H': return {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
        case 'I': return {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E};
        case 'L': return {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
        case 'M': return {0x11, 0x1B, 0x15, 0x11, 0x11, 0x11, 0x11};
        case 'N': return {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
        case 'O': return {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
        case 'P': return {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
        case 'R': return {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
        case 'S': return {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
        case 'T': return {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
        case 'U': return {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
        case 'V': return {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04};
        case 'W': return {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11};
        case 'X': return {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11};
        case 'Y': return {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04};
        case '0': return {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E};
        case '1': return {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
        case '2': return {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F};
        case '3': return {0x1F, 0x02, 0x04, 0x06, 0x01, 0x11, 0x0E};
        default: return {0x1F, 0x11, 0x15, 0x15, 0x15, 0x11, 0x1F};
    }
}

void blend_pixel_src_over_straight(uint8_t* dst, GravityCssColor src, float coverage) noexcept {
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float a_s = (static_cast<float>(src.a) / max_c) * std::clamp(coverage, 0.0F, 1.0F);
    if (a_s <= kAlphaEps) return;
    if (a_s >= 0.999F) {
        dst[0] = src.r;
        dst[1] = src.g;
        dst[2] = src.b;
        dst[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        return;
    }
    const float a_d = static_cast<float>(dst[3]) / max_c;
    const float out_a = a_s + a_d * (1.0F - a_s);
    if (out_a <= kAlphaEps) {
        dst[0] = 0U;
        dst[1] = 0U;
        dst[2] = 0U;
        dst[3] = 0U;
        return;
    }
    const float inv = a_d * (1.0F - a_s);
    dst[0] = static_cast<uint8_t>(std::clamp(std::lround((src.r * a_s + dst[0] * inv) / out_a),
                                             0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[1] = static_cast<uint8_t>(std::clamp(std::lround((src.g * a_s + dst[1] * inv) / out_a),
                                             0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[2] = static_cast<uint8_t>(std::clamp(std::lround((src.b * a_s + dst[2] * inv) / out_a),
                                             0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * max_c), 0L,
                                             static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
}

/* Exact Inigo Quilez Signed Distance Field (SDF) for rounded box per-quadrant */
float sd_rounded_box(float px,
                     float py,
                     float half_w,
                     float half_h,
                     const GravityCssCornerRadii& r) noexcept {
    float corner_r = 0.0F;
    if (px >= 0.0F && py < 0.0F) corner_r = r.top_right;
    else if (px >= 0.0F && py >= 0.0F) corner_r = r.bottom_right;
    else if (px < 0.0F && py >= 0.0F) corner_r = r.bottom_left;
    else corner_r = r.top_left;
    corner_r = std::min(corner_r, std::min(half_w, half_h));

    const float qx = std::fabs(px) - half_w + corner_r;
    const float qy = std::fabs(py) - half_h + corner_r;
    const float out_dist = std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F));
    const float in_dist = std::min(std::max(qx, qy), 0.0F);
    return out_dist + in_dist - corner_r;
}

float pixel_box_coverage(float px_center,
                         float py_center,
                         const GravityRect& rect,
                         const GravityCssCornerRadii& radii,
                         bool has_radius) noexcept {
    if (has_radius) {
        const float sd = sd_rounded_box(px_center - (rect.x + rect.width * kHalf),
                                        py_center - (rect.y + rect.height * kHalf),
                                        rect.width * kHalf, rect.height * kHalf, radii);
        return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
    }
    const float fx = px_center - kHalf;
    const float fy = py_center - kHalf;
    const float cx0 = std::max(fx, rect.x);
    const float cy0 = std::max(fy, rect.y);
    const float cx1 = std::min(fx + 1.0F, rect.x + rect.width);
    const float cy1 = std::min(fy + 1.0F, rect.y + rect.height);
    return std::max(0.0F, cx1 - cx0) * std::max(0.0F, cy1 - cy0);
}

bool compute_clipped_bounds(const PixelSurface& surf,
                            const GravityRect& rect,
                            const GravityRect& scissor,
                            int& ix0,
                            int& iy0,
                            int& ix1,
                            int& iy1) noexcept {
    const float x0 = std::max({0.0F, scissor.x, std::floor(rect.x)});
    const float y0 = std::max({0.0F, scissor.y, std::floor(rect.y)});
    const float x1 = std::min({static_cast<float>(surf.width), scissor.x + scissor.width,
                               std::ceil(rect.x + rect.width)});
    const float y1 = std::min({static_cast<float>(surf.height), scissor.y + scissor.height,
                               std::ceil(rect.y + rect.height)});
    if (x0 >= x1 || y0 >= y1) return false;
    ix0 = static_cast<int>(x0);
    iy0 = static_cast<int>(y0);
    ix1 = static_cast<int>(x1);
    iy1 = static_cast<int>(y1);
    return true;
}

void fill_rect_aa(const PixelSurface& surf,
                  const GravityRect& rect,
                  const GravityCssCornerRadii& radii,
                  GravityCssColor color,
                  const GravityRect& scissor) noexcept {
    if (rect.width <= 0.0F || rect.height <= 0.0F || color.a == 0U) return;
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, rect, scissor, ix0, iy0, ix1, iy1)) return;

    const bool has_radius = (radii.top_left > 0.0F || radii.top_right > 0.0F ||
                             radii.bottom_right > 0.0F || radii.bottom_left > 0.0F);
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float cov = pixel_box_coverage(
                static_cast<float>(px) + kHalf, static_cast<float>(py) + kHalf, rect, radii,
                has_radius);
            if (cov > 0.0F) {
                const size_t idx =
                    (static_cast<size_t>(py) * surf.width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
                blend_pixel_src_over_straight(&surf.rgba[idx], color, cov);
            }
        }
    }
}

void draw_box_shadow_aa(const PixelSurface& surf,
                        const GravityPaintCommand& cmd,
                        const GravityRect& scissor) noexcept {
    const GravityCssBoxShadow& sh = cmd.box_shadow;
    if (!sh.has_shadow || sh.color.a == 0U) return;
    const float expand = sh.spread_px + sh.blur_px;
    const GravityRect shadow_rect{
        cmd.rect.x + sh.offset_x_px - sh.spread_px,
        cmd.rect.y + sh.offset_y_px - sh.spread_px,
        std::max(0.0F, cmd.rect.width + 2.0F * sh.spread_px),
        std::max(0.0F, cmd.rect.height + 2.0F * sh.spread_px)};
    const GravityRect bounds{
        cmd.rect.x + sh.offset_x_px - expand,
        cmd.rect.y + sh.offset_y_px - expand,
        std::max(0.0F, cmd.rect.width + 2.0F * expand),
        std::max(0.0F, cmd.rect.height + 2.0F * expand)};

    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, bounds, scissor, ix0, iy0, ix1, iy1)) return;

    const float cx = shadow_rect.x + shadow_rect.width * kHalf;
    const float cy = shadow_rect.y + shadow_rect.height * kHalf;
    const float hw = shadow_rect.width * kHalf;
    const float hh = shadow_rect.height * kHalf;
    const float half_blur = std::max(kAaWidth, sh.blur_px * kHalf);

    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float sd = sd_rounded_box((static_cast<float>(px) + kHalf) - cx,
                                            (static_cast<float>(py) + kHalf) - cy, hw, hh,
                                            cmd.radii);
            const float t = std::clamp((half_blur - sd) / (2.0F * half_blur), 0.0F, 1.0F);
            const float smooth_cov = t * t * (3.0F - 2.0F * t);
            if (smooth_cov > kAlphaEps) {
                const size_t idx =
                    (static_cast<size_t>(py) * surf.width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
                blend_pixel_src_over_straight(&surf.rgba[idx], sh.color, smooth_cov);
            }
        }
    }
}

GravityCssColor sample_gradient_stop(const GravityCssGradient& grad, float t) noexcept {
    if (grad.stop_count == 0U) return GravityCssColor{};
    if (t <= grad.stops[0].position || grad.stop_count == 1U) return grad.stops[0].color;
    const uint8_t last = static_cast<uint8_t>(grad.stop_count - 1U);
    if (t >= grad.stops[last].position) return grad.stops[last].color;

    for (uint8_t i = 0U; i < last; ++i) {
        const auto& s0 = grad.stops[i];
        const auto& s1 = grad.stops[i + 1U];
        if (t >= s0.position && t <= s1.position) {
            const float span = s1.position - s0.position;
            const float u = (span > kAlphaEps) ? ((t - s0.position) / span) : 1.0F;
            return GravityCssColor{
                static_cast<uint8_t>(std::lround(s0.color.r + (s1.color.r - s0.color.r) * u)),
                static_cast<uint8_t>(std::lround(s0.color.g + (s1.color.g - s0.color.g) * u)),
                static_cast<uint8_t>(std::lround(s0.color.b + (s1.color.b - s0.color.b) * u)),
                static_cast<uint8_t>(std::lround(s0.color.a + (s1.color.a - s0.color.a) * u))};
        }
    }
    return grad.stops[last].color;
}

void fill_linear_gradient_aa(const PixelSurface& surf,
                             const GravityPaintCommand& cmd,
                             const GravityRect& scissor) noexcept {
    if (!cmd.gradient.has_gradient || cmd.gradient.stop_count < 2U ||
        cmd.rect.width <= 0.0F || cmd.rect.height <= 0.0F) {
        return;
    }
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, cmd.rect, scissor, ix0, iy0, ix1, iy1)) return;

    const float rad = cmd.gradient.angle_deg * (kPiFloat / kHalfCircleDegFloat);
    const float dx = std::sin(rad);
    const float dy = -std::cos(rad);
    const float hw = cmd.rect.width * kHalf;
    const float hh = cmd.rect.height * kHalf;
    const float cx = cmd.rect.x + hw;
    const float cy = cmd.rect.y + hh;
    const float half_grad_len = std::max(kAlphaEps, std::fabs(dx) * hw + std::fabs(dy) * hh);
    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);

    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float fcx = static_cast<float>(px) + kHalf;
            const float fcy = static_cast<float>(py) + kHalf;
            const float cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
            if (cov <= 0.0F) continue;
            const float proj = (fcx - cx) * dx + (fcy - cy) * dy;
            const float t = std::clamp((proj / (2.0F * half_grad_len)) + kHalf, 0.0F, 1.0F);
            const GravityCssColor col = sample_gradient_stop(cmd.gradient, t);
            const size_t idx =
                (static_cast<size_t>(py) * surf.width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
            blend_pixel_src_over_straight(&surf.rgba[idx], col, cov);
        }
    }
}

void stroke_styled_edge(const PixelSurface& surf,
                        const GravityRect& edge_rect,
                        GravityCssBorderStyle bstyle,
                        GravityCssColor color,
                        bool horizontal,
                        const GravityRect& scissor) noexcept {
    if (bstyle == GRAVITY_BORDER_NONE || edge_rect.width <= 0.0F || edge_rect.height <= 0.0F ||
        color.a == 0U) {
        return;
    }
    if (bstyle == GRAVITY_BORDER_SOLID) {
        fill_rect_aa(surf, edge_rect, GravityCssCornerRadii{}, color, scissor);
        return;
    }
    const float thick = horizontal ? edge_rect.height : edge_rect.width;
    const float span = horizontal ? edge_rect.width : edge_rect.height;
    if (bstyle == GRAVITY_BORDER_DOUBLE) {
        const float stripe = std::max(1.0F, thick * kDoubleThird);
        if (horizontal) {
            fill_rect_aa(surf, GravityRect{edge_rect.x, edge_rect.y, edge_rect.width, stripe},
                         {}, color, scissor);
            fill_rect_aa(surf,
                         GravityRect{edge_rect.x, edge_rect.y + edge_rect.height - stripe,
                                     edge_rect.width, stripe},
                         {}, color, scissor);
        } else {
            fill_rect_aa(surf, GravityRect{edge_rect.x, edge_rect.y, stripe, edge_rect.height},
                         {}, color, scissor);
            fill_rect_aa(surf,
                         GravityRect{edge_rect.x + edge_rect.width - stripe, edge_rect.y, stripe,
                                     edge_rect.height},
                         {}, color, scissor);
        }
        return;
    }
    const float period =
        std::max(2.0F, thick * (bstyle == GRAVITY_BORDER_DASHED ? kDashPeriodMult : kDotPeriodMult));
    const float on_len =
        (bstyle == GRAVITY_BORDER_DASHED) ? (thick * kDashDutyMult) : thick;
    for (float pos = 0.0F; pos < span; pos += period) {
        const float cur_len = std::min(on_len, span - pos);
        const GravityRect seg = horizontal
                                    ? GravityRect{edge_rect.x + pos, edge_rect.y, cur_len, thick}
                                    : GravityRect{edge_rect.x, edge_rect.y + pos, thick, cur_len};
        fill_rect_aa(surf, seg, GravityCssCornerRadii{}, color, scissor);
    }
}

void draw_image_bilinear(const PixelSurface& surf,
                         const GravityPaintCommand& cmd,
                         const GravityRect& scissor) noexcept {
    if (cmd.image_rgba == nullptr || cmd.image_width == 0U || cmd.image_height == 0U ||
        cmd.rect.width <= 0.0F || cmd.rect.height <= 0.0F) {
        return;
    }
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, cmd.rect, scissor, ix0, iy0, ix1, iy1)) return;

    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float fcx = static_cast<float>(px) + kHalf;
            const float fcy = static_cast<float>(py) + kHalf;
            const float clip_cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
            if (clip_cov <= 0.0F) continue;

            const float u =
                std::clamp((fcx - cmd.rect.x) / cmd.rect.width, 0.0F, 1.0F) *
                static_cast<float>(cmd.image_width - 1U);
            const float v =
                std::clamp((fcy - cmd.rect.y) / cmd.rect.height, 0.0F, 1.0F) *
                static_cast<float>(cmd.image_height - 1U);
            const uint32_t sx0 = static_cast<uint32_t>(std::floor(u));
            const uint32_t sy0 = static_cast<uint32_t>(std::floor(v));
            const uint32_t sx1 = std::min(cmd.image_width - 1U, sx0 + 1U);
            const uint32_t sy1 = std::min(cmd.image_height - 1U, sy0 + 1U);
            const float fx = u - static_cast<float>(sx0);
            const float fy = v - static_cast<float>(sy0);

            auto sample = [&](uint32_t x, uint32_t y) -> const uint8_t* {
                return cmd.image_rgba +
                       (static_cast<size_t>(y) * cmd.image_width + static_cast<size_t>(x)) *
                           kRgbaBytesPerPixel;
            };
            const uint8_t* p00 = sample(sx0, sy0);
            const uint8_t* p10 = sample(sx1, sy0);
            const uint8_t* p01 = sample(sx0, sy1);
            const uint8_t* p11 = sample(sx1, sy1);

            const float w00 = (1.0F - fx) * (1.0F - fy);
            const float w10 = fx * (1.0F - fy);
            const float w01 = (1.0F - fx) * fy;
            const float w11 = fx * fy;

            GravityCssColor src{};
            src.r = static_cast<uint8_t>(std::lround(p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11));
            src.g = static_cast<uint8_t>(std::lround(p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11));
            src.b = static_cast<uint8_t>(std::lround(p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11));
            src.a = static_cast<uint8_t>(std::lround(p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11));

            const size_t dst_idx =
                (static_cast<size_t>(py) * surf.width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
            blend_pixel_src_over_straight(&surf.rgba[dst_idx], src, clip_cov);
        }
    }
}

uint32_t next_utf8_cp(const char* s, size_t len, size_t& i) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i++]);
    if (b < 0x80U) return b;
    if ((b & 0xE0U) == 0xC0U && i < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x1FU) << 6U) | (b1 & 0x3FU);
    }
    if ((b & 0xF0U) == 0xE0U && i + 1U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
    }
    if ((b & 0xF8U) == 0xF0U && i + 2U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        const uint8_t b3 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
    }
    return static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
}

void rasterize_text_run(const PixelSurface& surf,
                        const GravityPaintCommand& cmd,
                        const GravityRect& scissor,
                        const GravityRasterizeOptions* opts) noexcept {
    if (cmd.text.data == nullptr || cmd.text.length == 0U || cmd.color.a == 0U) {
        return;
    }
    const float fs = cmd.font_size_px > 0.0F ? cmd.font_size_px
                                             : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const float char_adv =
        fs * static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    const float glyph_h = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                          static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    float cursor_x = cmd.rect.x;
    const float top_y = cmd.rect.y + std::max(0.0F, (cmd.rect.height - glyph_h) * kHalf);
    const float baseline_y = top_y + glyph_h;

    const bool has_glyph_port = (opts != nullptr && opts->glyph_port.rasterize_codepoint != nullptr);
    size_t i = 0U;
    while (i < cmd.text.length) {
        const uint32_t cp = next_utf8_cp(cmd.text.data, cmd.text.length, i);
        if (has_glyph_port) {
            GravityGlyphBitmap bmp{};
            void* gtok = nullptr;
            if (opts->glyph_port.rasterize_codepoint(
                    cp, fs, cmd.font_weight, &bmp, &gtok, opts->glyph_port.user_ctx)) {
                if (bmp.alpha_coverage != nullptr && bmp.width > 0U && bmp.height > 0U) {
                    const float gx = std::floor(cursor_x) + static_cast<float>(bmp.bearing_x);
                    const float gy = std::floor(baseline_y) - static_cast<float>(bmp.bearing_y);
                    const int ix0 = static_cast<int>(std::max({0.0F, scissor.x, gx}));
                    const int iy0 = static_cast<int>(std::max({0.0F, scissor.y, gy}));
                    const int ix1 = static_cast<int>(
                        std::min({static_cast<float>(surf.width), scissor.x + scissor.width,
                                  gx + static_cast<float>(bmp.width)}));
                    const int iy1 = static_cast<int>(
                        std::min({static_cast<float>(surf.height), scissor.y + scissor.height,
                                  gy + static_cast<float>(bmp.height)}));
                    for (int py = iy0; py < iy1; ++py) {
                        for (int px = ix0; px < ix1; ++px) {
                            const uint32_t bx = static_cast<uint32_t>(px - static_cast<int>(gx));
                            const uint32_t by = static_cast<uint32_t>(py - static_cast<int>(gy));
                            const uint8_t a = bmp.alpha_coverage[by * bmp.width + bx];
                            if (a > 0U) {
                                const float cov =
                                    static_cast<float>(a) / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
                                const size_t idx =
                                    (static_cast<size_t>(py) * surf.width + static_cast<size_t>(px)) *
                                    kRgbaBytesPerPixel;
                                blend_pixel_src_over_straight(&surf.rgba[idx], cmd.color, cov);
                            }
                        }
                    }
                }
                if (opts->glyph_port.free_glyph != nullptr) {
                    opts->glyph_port.free_glyph(gtok, opts->glyph_port.user_ctx);
                }
                cursor_x += bmp.advance_px > 0.0F ? bmp.advance_px : char_adv;
                continue;
            }
        }

        if (cp == ' ') {
            cursor_x += char_adv;
            continue;
        }
        const auto rows = glyph_rows_for_char(static_cast<uint8_t>(cp <= 0x7FU ? cp : '?'));
        const float px_w = std::max(1.0F, (char_adv * kSpaceWidthScale) / kBitmapCols);
        const float px_h = std::max(1.0F, glyph_h / kBitmapRows);
        for (int r = 0; r < 7; ++r) {
            for (int c = 0; c < 5; ++c) {
                if ((rows[static_cast<size_t>(r)] & (1U << (4 - c))) != 0U) {
                    const GravityRect dot{cursor_x + static_cast<float>(c) * px_w,
                                          top_y + static_cast<float>(r) * px_h, px_w, px_h};
                    fill_rect_aa(surf, dot, GravityCssCornerRadii{}, cmd.color, scissor);
                }
            }
        }
        cursor_x += char_adv;
    }
}

void composite_opacity_layer(const PixelSurface& parent,
                             const std::vector<uint8_t>& layer_rgba,
                             const GravityRect& clip,
                             float opacity) noexcept {
    if (opacity <= 0.0F) return;
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    const GravityRect full{0.0F, 0.0F, static_cast<float>(parent.width),
                           static_cast<float>(parent.height)};
    if (!compute_clipped_bounds(parent, full, clip, ix0, iy0, ix1, iy1)) return;
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const size_t idx =
                (static_cast<size_t>(py) * parent.width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
            const uint8_t sa = layer_rgba[idx + 3U];
            if (sa == 0U) continue;
            const GravityCssColor src{
                layer_rgba[idx + 0U], layer_rgba[idx + 1U], layer_rgba[idx + 2U], sa};
            blend_pixel_src_over_straight(&parent.rgba[idx], src, opacity);
        }
    }
}

void composite_transform_layer(const PixelSurface& parent,
                               const std::vector<uint8_t>& layer_rgba,
                               const GravityCssTransform2D& xf,
                               const GravityRect& origin_rect,
                               const GravityRect& clip) noexcept {
    const float det = xf.a * xf.d - xf.b * xf.c;
    if (std::fabs(det) <= kDetEps) return;
    const float inv_det = 1.0F / det;

    /* CSS transforms pivot around element's border-box center (`transform-origin: 50% 50%`) */
    const float ox = origin_rect.x + origin_rect.width * kHalf;
    const float oy = origin_rect.y + origin_rect.height * kHalf;

    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    const GravityRect full{0.0F, 0.0F, static_cast<float>(parent.width),
                           static_cast<float>(parent.height)};
    if (!compute_clipped_bounds(parent, full, clip, ix0, iy0, ix1, iy1)) return;

    const bool pure_translate =
        (std::fabs(xf.a - 1.0F) <= kDetEps && std::fabs(xf.d - 1.0F) <= kDetEps &&
         std::fabs(xf.b) <= kDetEps && std::fabs(xf.c) <= kDetEps);

    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            float sx = 0.0F;
            float sy = 0.0F;
            if (pure_translate) {
                sx = static_cast<float>(px) - xf.tx;
                sy = static_cast<float>(py) - xf.ty;
            } else {
                const float rx = (static_cast<float>(px) + kHalf) - ox - xf.tx;
                const float ry = (static_cast<float>(py) + kHalf) - oy - xf.ty;
                sx = ox + (xf.d * rx - xf.c * ry) * inv_det - kHalf;
                sy = oy + (-xf.b * rx + xf.a * ry) * inv_det - kHalf;
            }

            if (sx < 0.0F || sy < 0.0F ||
                sx > static_cast<float>(parent.width - 1U) ||
                sy > static_cast<float>(parent.height - 1U)) {
                continue;
            }
            const int ix = static_cast<int>(std::lround(sx));
            const int iy = static_cast<int>(std::lround(sy));
            const size_t sidx =
                (static_cast<size_t>(iy) * parent.width + static_cast<size_t>(ix)) * kRgbaBytesPerPixel;
            const uint8_t sa = layer_rgba[sidx + 3U];
            if (sa == 0U) continue;
            const GravityCssColor src{
                layer_rgba[sidx + 0U], layer_rgba[sidx + 1U], layer_rgba[sidx + 2U], sa};
            const size_t didx =
                (static_cast<size_t>(py) * parent.width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
            blend_pixel_src_over_straight(&parent.rgba[didx], src, 1.0F);
        }
    }
}

GravityRect intersect_rect(const GravityRect& a, const GravityRect& b) noexcept {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.width, b.x + b.width);
    const float y1 = std::min(a.y + a.height, b.y + b.height);
    return GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
}

} /* namespace */

extern "C" {

GravityStatus gravity_framebuffer_create(uint32_t width,
                                         uint32_t height,
                                         const GravityAllocator* allocator,
                                         GravityFramebuffer** out_fb) {
    if (out_fb == nullptr || width == 0U || height == 0U) return GRAVITY_ERR_INVALID_ARG;
    *out_fb = nullptr;

    size_t pixels = 0U;
    size_t byte_len = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(width), static_cast<size_t>(height), &pixels) ||
        !gravity_checked_mul_size(pixels, kRgbaBytesPerPixel, &byte_len)) {
        return GRAVITY_ERR_OVERFLOW;
    }

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityFramebuffer), alignof(GravityFramebuffer));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* fb = new (mem) GravityFramebuffer();
    fb->allocator = alloc;
    fb->width = width;
    fb->height = height;
    fb->rgba.assign(byte_len, 0U);
    *out_fb = fb;
    return GRAVITY_OK;
}

void gravity_framebuffer_destroy(GravityFramebuffer* fb) {
    if (fb == nullptr) return;
    const GravityAllocator* alloc = fb->allocator;
    fb->~GravityFramebuffer();
    gravity_free_aligned(alloc, fb, sizeof(GravityFramebuffer), alignof(GravityFramebuffer));
}

void gravity_framebuffer_clear(GravityFramebuffer* fb, GravityCssColor color) {
    if (fb == nullptr) return;
    for (size_t i = 0U; i + 3U < fb->rgba.size(); i += kRgbaBytesPerPixel) {
        fb->rgba[i + 0U] = color.r;
        fb->rgba[i + 1U] = color.g;
        fb->rgba[i + 2U] = color.b;
        fb->rgba[i + 3U] = color.a;
    }
}

uint32_t gravity_framebuffer_width(const GravityFramebuffer* fb) {
    return fb != nullptr ? fb->width : 0U;
}

uint32_t gravity_framebuffer_height(const GravityFramebuffer* fb) {
    return fb != nullptr ? fb->height : 0U;
}

const uint8_t* gravity_framebuffer_pixels(const GravityFramebuffer* fb, size_t* out_byte_len) {
    if (out_byte_len != nullptr) *out_byte_len = fb != nullptr ? fb->rgba.size() : 0U;
    return fb != nullptr ? fb->rgba.data() : nullptr;
}

GravityStatus gravity_paint_rasterize_ex(const GravityDisplayList* list,
                                         const GravityRect* damage_clip,
                                         const GravityRasterizeOptions* opts,
                                         GravityFramebuffer* fb) {
    if (list == nullptr || fb == nullptr) return GRAVITY_ERR_INVALID_ARG;

    const GravityRect full_vp{0.0F, 0.0F, static_cast<float>(fb->width),
                              static_cast<float>(fb->height)};
    const GravityRect base_clip =
        damage_clip != nullptr ? intersect_rect(full_vp, *damage_clip) : full_vp;
    if (base_clip.width <= 0.0F || base_clip.height <= 0.0F) {
        return GRAVITY_OK;
    }

    std::vector<GravityRect> clip_stack{base_clip};
    std::vector<CompositorLayer> layer_stack;
    auto active_surface = [&]() -> PixelSurface {
        if (layer_stack.empty()) return PixelSurface{fb->rgba.data(), fb->width, fb->height};
        return PixelSurface{layer_stack.back().offscreen.data(), fb->width, fb->height};
    };

    const size_t n = gravity_display_list_command_count(list);
    for (size_t i = 0U; i < n; ++i) {
        GravityPaintCommand cmd{};
        gravity_display_list_get_command(list, i, &cmd);
        const GravityRect active_clip = clip_stack.back();
        const PixelSurface surf = active_surface();

        switch (cmd.kind) {
            case GRAVITY_PAINT_PUSH_CLIP:
                clip_stack.push_back(intersect_rect(active_clip, cmd.rect));
                break;
            case GRAVITY_PAINT_POP_CLIP:
                if (clip_stack.size() > 1U) clip_stack.pop_back();
                break;
            case GRAVITY_PAINT_PUSH_OPACITY: {
                CompositorLayer layer;
                layer.kind = CompositorLayer::Kind::Opacity;
                layer.opacity = std::clamp(cmd.opacity, 0.0F, 1.0F);
                layer.offscreen.assign(fb->rgba.size(), 0U);
                layer_stack.push_back(std::move(layer));
                break;
            }
            case GRAVITY_PAINT_POP_OPACITY: {
                if (!layer_stack.empty() && layer_stack.back().kind == CompositorLayer::Kind::Opacity) {
                    CompositorLayer top = std::move(layer_stack.back());
                    layer_stack.pop_back();
                    composite_opacity_layer(active_surface(), top.offscreen, active_clip, top.opacity);
                }
                break;
            }
            case GRAVITY_PAINT_PUSH_TRANSFORM: {
                CompositorLayer layer;
                layer.kind = CompositorLayer::Kind::Transform;
                layer.transform = cmd.transform;
                layer.origin_rect = cmd.rect;
                layer.offscreen.assign(fb->rgba.size(), 0U);
                layer_stack.push_back(std::move(layer));
                break;
            }
            case GRAVITY_PAINT_POP_TRANSFORM: {
                if (!layer_stack.empty() &&
                    layer_stack.back().kind == CompositorLayer::Kind::Transform) {
                    CompositorLayer top = std::move(layer_stack.back());
                    layer_stack.pop_back();
                    composite_transform_layer(
                        active_surface(), top.offscreen, top.transform, top.origin_rect, active_clip);
                }
                break;
            }
            case GRAVITY_PAINT_BOX_SHADOW:
                draw_box_shadow_aa(surf, cmd, active_clip);
                break;
            case GRAVITY_PAINT_FILL_RECT:
                fill_rect_aa(surf, cmd.rect, cmd.radii, cmd.color, active_clip);
                break;
            case GRAVITY_PAINT_LINEAR_GRADIENT:
                fill_linear_gradient_aa(surf, cmd, active_clip);
                break;
            case GRAVITY_PAINT_DRAW_IMAGE:
                draw_image_bilinear(surf, cmd, active_clip);
                break;
            case GRAVITY_PAINT_STROKE_BORDER: {
                const GravityRect top_r{cmd.rect.x, cmd.rect.y, cmd.rect.width, cmd.border_widths.top};
                const GravityRect right_r{cmd.rect.x + cmd.rect.width - cmd.border_widths.right,
                                          cmd.rect.y, cmd.border_widths.right, cmd.rect.height};
                const GravityRect bot_r{
                    cmd.rect.x, cmd.rect.y + cmd.rect.height - cmd.border_widths.bottom,
                    cmd.rect.width, cmd.border_widths.bottom};
                const GravityRect left_r{cmd.rect.x, cmd.rect.y, cmd.border_widths.left, cmd.rect.height};
                stroke_styled_edge(surf, top_r, cmd.border_styles[0], cmd.border_colors[0], true, active_clip);
                stroke_styled_edge(surf, right_r, cmd.border_styles[1], cmd.border_colors[1], false, active_clip);
                stroke_styled_edge(surf, bot_r, cmd.border_styles[2], cmd.border_colors[2], true, active_clip);
                stroke_styled_edge(surf, left_r, cmd.border_styles[3], cmd.border_colors[3], false, active_clip);
                break;
            }
            case GRAVITY_PAINT_DRAW_TEXT:
                rasterize_text_run(surf, cmd, active_clip, opts);
                break;
        }
    }
    return GRAVITY_OK;
}

GravityStatus gravity_paint_rasterize(const GravityDisplayList* list,
                                      const GravityRect* damage_clip,
                                      GravityFramebuffer* fb) {
    return gravity_paint_rasterize_ex(list, damage_clip, nullptr, fb);
}

GravityStatus gravity_framebuffer_write_ppm(const GravityFramebuffer* fb,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_ppm) {
    if (fb == nullptr || out_ppm == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_ppm = GravityOwnedBuffer{};

    char header[64]{};
    const int hlen =
        std::snprintf(header, sizeof(header), "P6\n%u %u\n%d\n", fb->width, fb->height,
                      static_cast<int>(GRAVITY_CSS_CHANNEL_MAX));
    if (hlen <= 0) return GRAVITY_ERR_INTERNAL;

    size_t rgb_bytes = 0U;
    size_t total_bytes = 0U;
    const size_t pixels = static_cast<size_t>(fb->width) * fb->height;
    if (!gravity_checked_mul_size(pixels, kRgbBytesPerPixel, &rgb_bytes) ||
        !gravity_checked_add_size(static_cast<size_t>(hlen), rgb_bytes, &total_bytes)) {
        return GRAVITY_ERR_OVERFLOW;
    }

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    uint8_t* buf = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, total_bytes, alignof(uint8_t)));
    if (buf == nullptr) return GRAVITY_ERR_OOM;

    std::memcpy(buf, header, static_cast<size_t>(hlen));
    uint8_t* dst = buf + hlen;
    for (size_t p = 0U; p < pixels; ++p) {
        const size_t si = p * kRgbaBytesPerPixel;
        const size_t di = p * kRgbBytesPerPixel;
        dst[di + 0U] = fb->rgba[si + 0U];
        dst[di + 1U] = fb->rgba[si + 1U];
        dst[di + 2U] = fb->rgba[si + 2U];
    }
    out_ppm->data = buf;
    out_ppm->length = total_bytes;
    out_ppm->capacity = total_bytes;
    out_ppm->allocator = alloc;
    return GRAVITY_OK;
}

} /* extern "C" */
