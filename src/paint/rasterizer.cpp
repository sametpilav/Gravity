#include "gravity/paint/paint.h"
#include "gravity/core/spec_constants.h"
#include "rasterizer_simd_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__GNUC__) || defined(__clang__)
#include <cpuid.h>
#endif
#endif

struct GravityFramebuffer {
    const GravityAllocator* allocator = nullptr;
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
};

namespace {

constexpr size_t kRgbaBytesPerPixel = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);
constexpr size_t kRgbBytesPerPixel = 3U;
constexpr int32_t kTileSize = static_cast<int32_t>(GRAVITY_PAINT_TILE_SIZE);
constexpr size_t kTileMaxPixels =
    static_cast<size_t>(GRAVITY_PAINT_TILE_SIZE) * static_cast<size_t>(GRAVITY_PAINT_TILE_SIZE);
constexpr size_t kTileStackBufferBytes = kTileMaxPixels * kRgbaBytesPerPixel;
constexpr float kHalf = 0.5F;
constexpr float kAaWidth = 0.75F;
constexpr float kOpaqueAlphaThreshold = 0.999F;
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
constexpr float kTransformMarginPx = 2.0F;
constexpr size_t kParallelMinTiles = 2U;

#if defined(__x86_64__) || defined(_M_X64)
constexpr int kCpuidLeafBasic = 1;
constexpr int kCpuidLeafExtended = 7;
constexpr uint32_t kCpuidBitOsXSave = 1U << 27U;
constexpr uint32_t kCpuidBitAvx = 1U << 28U;
constexpr uint32_t kCpuidBitAvx2 = 1U << 5U;
constexpr uint64_t kXcr0XmmYmmMask = 0x6ULL;
#endif

bool detect_avx2_support() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
    int info0[4]{};
    __cpuid(info0, 0);
    if (info0[0] < kCpuidLeafExtended) {
        return false;
    }
    int info1[4]{};
    __cpuid(info1, kCpuidLeafBasic);
    const uint32_t ecx1 = static_cast<uint32_t>(info1[2]);
    if ((ecx1 & kCpuidBitOsXSave) == 0U || (ecx1 & kCpuidBitAvx) == 0U) {
        return false;
    }
    const uint64_t xcr0 = _xgetbv(0);
    if ((xcr0 & kXcr0XmmYmmMask) != kXcr0XmmYmmMask) {
        return false;
    }
    int info7[4]{};
    __cpuidex(info7, kCpuidLeafExtended, 0);
    return (static_cast<uint32_t>(info7[1]) & kCpuidBitAvx2) != 0U;
#elif defined(__GNUC__) || defined(__clang__)
    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    if (__get_cpuid(0U, &eax, &ebx, &ecx, &edx) == 0 || eax < static_cast<unsigned int>(kCpuidLeafExtended)) {
        return false;
    }
    if (__get_cpuid(static_cast<unsigned int>(kCpuidLeafBasic), &eax, &ebx, &ecx, &edx) == 0) {
        return false;
    }
    if ((ecx & kCpuidBitOsXSave) == 0U || (ecx & kCpuidBitAvx) == 0U) {
        return false;
    }
    unsigned int xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    if ((static_cast<uint64_t>(xcr0_lo) & kXcr0XmmYmmMask) != kXcr0XmmYmmMask) {
        return false;
    }
    unsigned int eax7 = 0U, ebx7 = 0U, ecx7 = 0U, edx7 = 0U;
    if (__get_cpuid_count(static_cast<unsigned int>(kCpuidLeafExtended), 0U,
                           &eax7, &ebx7, &ecx7, &edx7) == 0) {
        return false;
    }
    return (ebx7 & kCpuidBitAvx2) != 0U;
#else
    return false;
#endif
#else
    return false;
#endif
}

bool cpu_has_avx2_cached() noexcept {
    static const bool s_has_avx2 = detect_avx2_support();
    return s_has_avx2;
}

bool cpu_has_neon_cached() noexcept {
#if defined(__aarch64__) && !defined(_MSC_VER)
    return true;
#else
    return false;
#endif
}

struct PixelSurface {
    uint8_t* rgba = nullptr;
    int32_t origin_x = 0;
    int32_t origin_y = 0;
    uint32_t width = 0U;
    uint32_t height = 0U;
    uint32_t stride_px = 0U;
};

inline uint8_t* surface_pixel_ptr(const PixelSurface& surf, int px, int py) noexcept {
    const size_t ly = static_cast<size_t>(py - surf.origin_y);
    const size_t lx = static_cast<size_t>(px - surf.origin_x);
    return surf.rgba + (ly * surf.stride_px + lx) * kRgbaBytesPerPixel;
}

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

void dispatch_blend_solid_span(uint8_t* dst_rgba,
                               size_t count,
                               GravityCssColor src,
                               float coverage,
                               bool use_simd) noexcept {
    if (count == 0U || dst_rgba == nullptr) return;
#if defined(__x86_64__) || defined(_M_X64)
    if (use_simd && cpu_has_avx2_cached()) {
        gravity::paint_internal::avx2_blend_solid_span(dst_rgba, count, src, coverage);
        return;
    }
#elif defined(__aarch64__) && !defined(_MSC_VER)
    if (use_simd && cpu_has_neon_cached()) {
        gravity::paint_internal::neon_blend_solid_span(dst_rgba, count, src, coverage);
        return;
    }
#else
    (void)use_simd;
#endif
    for (size_t i = 0U; i < count; ++i) {
        gravity::paint_internal::blend_pixel_scalar(
            dst_rgba + i * kRgbaBytesPerPixel, src, coverage);
    }
}

void dispatch_blend_rgba_span(uint8_t* dst_rgba,
                              const uint8_t* src_rgba,
                              size_t count,
                              float coverage_scale,
                              bool use_simd) noexcept {
    if (count == 0U || dst_rgba == nullptr || src_rgba == nullptr) return;
#if defined(__x86_64__) || defined(_M_X64)
    if (use_simd && cpu_has_avx2_cached()) {
        gravity::paint_internal::avx2_blend_rgba_span(dst_rgba, src_rgba, count, coverage_scale);
        return;
    }
#elif defined(__aarch64__) && !defined(_MSC_VER)
    if (use_simd && cpu_has_neon_cached()) {
        gravity::paint_internal::neon_blend_rgba_span(dst_rgba, src_rgba, count, coverage_scale);
        return;
    }
#else
    (void)use_simd;
#endif
    for (size_t i = 0U; i < count; ++i) {
        const uint8_t* sp = src_rgba + i * kRgbaBytesPerPixel;
        if (sp[3] == 0U) continue;
        const GravityCssColor src{sp[0], sp[1], sp[2], sp[3]};
        gravity::paint_internal::blend_pixel_scalar(
            dst_rgba + i * kRgbaBytesPerPixel, src, coverage_scale);
    }
}

void dispatch_blend_alpha_mask_span(uint8_t* dst_rgba,
                                    const uint8_t* coverage_u8,
                                    size_t count,
                                    GravityCssColor src,
                                    bool use_simd) noexcept {
    if (count == 0U || dst_rgba == nullptr || coverage_u8 == nullptr || src.a == 0U) return;
#if defined(__x86_64__) || defined(_M_X64)
    if (use_simd && cpu_has_avx2_cached()) {
        gravity::paint_internal::avx2_blend_alpha_mask_span(dst_rgba, coverage_u8, count, src);
        return;
    }
#elif defined(__aarch64__) && !defined(_MSC_VER)
    if (use_simd && cpu_has_neon_cached()) {
        gravity::paint_internal::neon_blend_alpha_mask_span(dst_rgba, coverage_u8, count, src);
        return;
    }
#else
    (void)use_simd;
#endif
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    for (size_t i = 0U; i < count; ++i) {
        const uint8_t a = coverage_u8[i];
        if (a > 0U) {
            gravity::paint_internal::blend_pixel_scalar(
                dst_rgba + i * kRgbaBytesPerPixel, src, static_cast<float>(a) / max_c);
        }
    }
}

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

GravityRect intersect_rect(const GravityRect& a, const GravityRect& b) noexcept {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.width, b.x + b.width);
    const float y1 = std::min(a.y + a.height, b.y + b.height);
    return GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
}

GravityRect union_rect(const GravityRect& a, const GravityRect& b) noexcept {
    if (a.width <= 0.0F || a.height <= 0.0F) return b;
    if (b.width <= 0.0F || b.height <= 0.0F) return a;
    const float x0 = std::min(a.x, b.x);
    const float y0 = std::min(a.y, b.y);
    const float x1 = std::max(a.x + a.width, b.x + b.width);
    const float y1 = std::max(a.y + a.height, b.y + b.height);
    return GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
}

bool compute_clipped_bounds(const PixelSurface& surf,
                            const GravityRect& rect,
                            const GravityRect& scissor,
                            int& ix0,
                            int& iy0,
                            int& ix1,
                            int& iy1) noexcept {
    const float sx0 = static_cast<float>(surf.origin_x);
    const float sy0 = static_cast<float>(surf.origin_y);
    const float sx1 = static_cast<float>(surf.origin_x + static_cast<int32_t>(surf.width));
    const float sy1 = static_cast<float>(surf.origin_y + static_cast<int32_t>(surf.height));
    const float x0 = std::max({sx0, scissor.x, std::floor(rect.x)});
    const float y0 = std::max({sy0, scissor.y, std::floor(rect.y)});
    const float x1 = std::min({sx1, scissor.x + scissor.width, std::ceil(rect.x + rect.width)});
    const float y1 = std::min({sy1, scissor.y + scissor.height, std::ceil(rect.y + rect.height)});
    if (x0 >= x1 || y0 >= y1) return false;
    ix0 = static_cast<int>(x0);
    iy0 = static_cast<int>(y0);
    ix1 = static_cast<int>(x1);
    iy1 = static_cast<int>(y1);
    return true;
}

void compute_opaque_interior_box(const GravityRect& rect,
                                 const GravityCssCornerRadii& radii,
                                 bool has_radius,
                                 int ix0,
                                 int iy0,
                                 int ix1,
                                 int iy1,
                                 int& in_x0,
                                 int& in_y0,
                                 int& in_x1,
                                 int& in_y1) noexcept {
    in_x0 = ix1;
    in_y0 = iy1;
    in_x1 = ix1;
    in_y1 = iy1;

    float inset = 0.0F;
    if (has_radius) {
        const float r_max = std::min(
            std::max({radii.top_left, radii.top_right, radii.bottom_right, radii.bottom_left}),
            std::min(rect.width * kHalf, rect.height * kHalf));
        inset = r_max + 1.0F;
    }
    if (rect.width <= 2.0F * inset || rect.height <= 2.0F * inset) {
        return;
    }

    const int cx0 = std::max(ix0, static_cast<int>(std::ceil(rect.x + inset)));
    const int cy0 = std::max(iy0, static_cast<int>(std::ceil(rect.y + inset)));
    const int cx1 = std::min(ix1, static_cast<int>(std::floor(rect.x + rect.width - inset)));
    const int cy1 = std::min(iy1, static_cast<int>(std::floor(rect.y + rect.height - inset)));
    if (cx0 < cx1 && cy0 < cy1) {
        in_x0 = cx0;
        in_y0 = cy0;
        in_x1 = cx1;
        in_y1 = cy1;
    }
}

void fill_rect_aa(const PixelSurface& surf,
                  const GravityRect& rect,
                  const GravityCssCornerRadii& radii,
                  GravityCssColor color,
                  const GravityRect& scissor,
                  bool use_simd) noexcept {
    if (rect.width <= 0.0F || rect.height <= 0.0F || color.a == 0U) return;
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, rect, scissor, ix0, iy0, ix1, iy1)) return;

    const bool has_radius = (radii.top_left > 0.0F || radii.top_right > 0.0F ||
                             radii.bottom_right > 0.0F || radii.bottom_left > 0.0F);
    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    compute_opaque_interior_box(rect, radii, has_radius, ix0, iy0, ix1, iy1,
                                in_x0, in_y0, in_x1, in_y1);

    for (int py = iy0; py < iy1; ++py) {
        const bool row_has_interior = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        const int left_end = row_has_interior ? in_x0 : ix1;
        for (int px = ix0; px < left_end; ++px) {
            const float cov = pixel_box_coverage(
                static_cast<float>(px) + kHalf, static_cast<float>(py) + kHalf, rect, radii,
                has_radius);
            if (cov > 0.0F) {
                gravity::paint_internal::blend_pixel_scalar(
                    surface_pixel_ptr(surf, px, py), color, cov);
            }
        }
        if (row_has_interior) {
            dispatch_blend_solid_span(surface_pixel_ptr(surf, in_x0, py),
                                      static_cast<size_t>(in_x1 - in_x0), color, 1.0F, use_simd);
            for (int px = in_x1; px < ix1; ++px) {
                const float cov = pixel_box_coverage(
                    static_cast<float>(px) + kHalf, static_cast<float>(py) + kHalf, rect, radii,
                    has_radius);
                if (cov > 0.0F) {
                    gravity::paint_internal::blend_pixel_scalar(
                        surface_pixel_ptr(surf, px, py), color, cov);
                }
            }
        }
    }
}

void draw_box_shadow_aa(const PixelSurface& surf,
                        const GravityPaintCommand& cmd,
                        const GravityRect& scissor,
                        bool use_simd) noexcept {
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

    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    const float r_max = std::min(
        std::max({cmd.radii.top_left, cmd.radii.top_right, cmd.radii.bottom_right,
                  cmd.radii.bottom_left}),
        std::min(hw, hh));
    const float core_inset = r_max + half_blur + 1.0F;
    if (shadow_rect.width > 2.0F * core_inset && shadow_rect.height > 2.0F * core_inset) {
        const int cx0 = std::max(ix0, static_cast<int>(std::ceil(shadow_rect.x + core_inset)));
        const int cy0 = std::max(iy0, static_cast<int>(std::ceil(shadow_rect.y + core_inset)));
        const int cx1 =
            std::min(ix1, static_cast<int>(std::floor(shadow_rect.x + shadow_rect.width - core_inset)));
        const int cy1 =
            std::min(iy1, static_cast<int>(std::floor(shadow_rect.y + shadow_rect.height - core_inset)));
        if (cx0 < cx1 && cy0 < cy1) {
            in_x0 = cx0;
            in_y0 = cy0;
            in_x1 = cx1;
            in_y1 = cy1;
        }
    }

    auto shadow_edge_px = [&](int px, int py) noexcept {
        const float sd = sd_rounded_box((static_cast<float>(px) + kHalf) - cx,
                                        (static_cast<float>(py) + kHalf) - cy, hw, hh, cmd.radii);
        const float t = std::clamp((half_blur - sd) / (2.0F * half_blur), 0.0F, 1.0F);
        const float smooth_cov = t * t * (3.0F - 2.0F * t);
        if (smooth_cov > kAlphaEps) {
            gravity::paint_internal::blend_pixel_scalar(
                surface_pixel_ptr(surf, px, py), sh.color, smooth_cov);
        }
    };

    for (int py = iy0; py < iy1; ++py) {
        const bool row_has_core = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        const int left_end = row_has_core ? in_x0 : ix1;
        for (int px = ix0; px < left_end; ++px) {
            shadow_edge_px(px, py);
        }
        if (row_has_core) {
            dispatch_blend_solid_span(surface_pixel_ptr(surf, in_x0, py),
                                      static_cast<size_t>(in_x1 - in_x0), sh.color, 1.0F, use_simd);
            for (int px = in_x1; px < ix1; ++px) {
                shadow_edge_px(px, py);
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
                             const GravityRect& scissor,
                             bool use_simd) noexcept {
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
    const float inv_grad_span = 1.0F / (2.0F * half_grad_len);
    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);

    bool all_stops_opaque = true;
    for (uint8_t s = 0U; s < cmd.gradient.stop_count; ++s) {
        if (cmd.gradient.stops[s].color.a < static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)) {
            all_stops_opaque = false;
            break;
        }
    }

    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    compute_opaque_interior_box(cmd.rect, cmd.radii, has_radius, ix0, iy0, ix1, iy1,
                                in_x0, in_y0, in_x1, in_y1);

    std::array<uint8_t, kTileStackBufferBytes> span_rgba{};

    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kHalf;
        const float row_proj_y = (fcy - cy) * dy;
        const bool row_has_interior = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        const int left_end = row_has_interior ? in_x0 : ix1;

        for (int px = ix0; px < left_end; ++px) {
            const float fcx = static_cast<float>(px) + kHalf;
            const float cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
            if (cov <= 0.0F) continue;
            const float proj = (fcx - cx) * dx + row_proj_y;
            const float t = std::clamp((proj * inv_grad_span) + kHalf, 0.0F, 1.0F);
            const GravityCssColor col = sample_gradient_stop(cmd.gradient, t);
            gravity::paint_internal::blend_pixel_scalar(
                surface_pixel_ptr(surf, px, py), col, cov);
        }

        if (row_has_interior) {
            int cur_x = in_x0;
            while (cur_x < in_x1) {
                const int chunk_px = std::min(in_x1 - cur_x, kTileSize);
                if (all_stops_opaque) {
                    uint8_t* dst = surface_pixel_ptr(surf, cur_x, py);
                    for (int k = 0; k < chunk_px; ++k) {
                        const float fcx = static_cast<float>(cur_x + k) + kHalf;
                        const float proj = (fcx - cx) * dx + row_proj_y;
                        const float t = std::clamp((proj * inv_grad_span) + kHalf, 0.0F, 1.0F);
                        const GravityCssColor col = sample_gradient_stop(cmd.gradient, t);
                        uint8_t* p = dst + static_cast<size_t>(k) * kRgbaBytesPerPixel;
                        p[0] = col.r;
                        p[1] = col.g;
                        p[2] = col.b;
                        p[3] = col.a;
                    }
                } else {
                    for (int k = 0; k < chunk_px; ++k) {
                        const float fcx = static_cast<float>(cur_x + k) + kHalf;
                        const float proj = (fcx - cx) * dx + row_proj_y;
                        const float t = std::clamp((proj * inv_grad_span) + kHalf, 0.0F, 1.0F);
                        const GravityCssColor col = sample_gradient_stop(cmd.gradient, t);
                        const size_t idx = static_cast<size_t>(k) * kRgbaBytesPerPixel;
                        span_rgba[idx + 0U] = col.r;
                        span_rgba[idx + 1U] = col.g;
                        span_rgba[idx + 2U] = col.b;
                        span_rgba[idx + 3U] = col.a;
                    }
                    dispatch_blend_rgba_span(surface_pixel_ptr(surf, cur_x, py), span_rgba.data(),
                                             static_cast<size_t>(chunk_px), 1.0F, use_simd);
                }
                cur_x += chunk_px;
            }

            for (int px = in_x1; px < ix1; ++px) {
                const float fcx = static_cast<float>(px) + kHalf;
                const float cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
                if (cov <= 0.0F) continue;
                const float proj = (fcx - cx) * dx + row_proj_y;
                const float t = std::clamp((proj * inv_grad_span) + kHalf, 0.0F, 1.0F);
                const GravityCssColor col = sample_gradient_stop(cmd.gradient, t);
                gravity::paint_internal::blend_pixel_scalar(
                    surface_pixel_ptr(surf, px, py), col, cov);
            }
        }
    }
}

void stroke_styled_edge(const PixelSurface& surf,
                        const GravityRect& edge_rect,
                        GravityCssBorderStyle bstyle,
                        GravityCssColor color,
                        bool horizontal,
                        const GravityRect& scissor,
                        bool use_simd) noexcept {
    if (bstyle == GRAVITY_BORDER_NONE || edge_rect.width <= 0.0F || edge_rect.height <= 0.0F ||
        color.a == 0U) {
        return;
    }
    if (bstyle == GRAVITY_BORDER_SOLID) {
        fill_rect_aa(surf, edge_rect, GravityCssCornerRadii{}, color, scissor, use_simd);
        return;
    }
    const float thick = horizontal ? edge_rect.height : edge_rect.width;
    const float span = horizontal ? edge_rect.width : edge_rect.height;
    if (bstyle == GRAVITY_BORDER_DOUBLE) {
        const float stripe = std::max(1.0F, thick * kDoubleThird);
        if (horizontal) {
            fill_rect_aa(surf, GravityRect{edge_rect.x, edge_rect.y, edge_rect.width, stripe},
                         {}, color, scissor, use_simd);
            fill_rect_aa(surf,
                         GravityRect{edge_rect.x, edge_rect.y + edge_rect.height - stripe,
                                     edge_rect.width, stripe},
                         {}, color, scissor, use_simd);
        } else {
            fill_rect_aa(surf, GravityRect{edge_rect.x, edge_rect.y, stripe, edge_rect.height},
                         {}, color, scissor, use_simd);
            fill_rect_aa(surf,
                         GravityRect{edge_rect.x + edge_rect.width - stripe, edge_rect.y, stripe,
                                     edge_rect.height},
                         {}, color, scissor, use_simd);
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
        fill_rect_aa(surf, seg, GravityCssCornerRadii{}, color, scissor, use_simd);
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

            gravity::paint_internal::blend_pixel_scalar(
                surface_pixel_ptr(surf, px, py), src, clip_cov);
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

struct PreparedGlyphQuad {
    bool is_bitmap_dot_glyph = false;
    uint32_t codepoint = 0U;
    float gx = 0.0F;
    float gy = 0.0F;
    float px_w = 0.0F;
    float px_h = 0.0F;
    uint32_t w = 0U;
    uint32_t h = 0U;
    size_t alpha_offset = 0U;
};

struct PreparedTextRun {
    std::vector<PreparedGlyphQuad> quads;
    GravityRect bounds{};
};

PreparedTextRun prepare_text_run(const GravityPaintCommand& cmd,
                                 const GravityRasterizeOptions* opts,
                                 std::vector<uint8_t>& alpha_pool) {
    PreparedTextRun run;
    if (cmd.text.data == nullptr || cmd.text.length == 0U || cmd.color.a == 0U) {
        return run;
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
                    PreparedGlyphQuad q{};
                    q.gx = std::floor(cursor_x) + static_cast<float>(bmp.bearing_x);
                    q.gy = std::floor(baseline_y) - static_cast<float>(bmp.bearing_y);
                    q.w = bmp.width;
                    q.h = bmp.height;
                    const size_t byte_cnt =
                        static_cast<size_t>(bmp.width) * static_cast<size_t>(bmp.height);
                    q.alpha_offset = alpha_pool.size();
                    alpha_pool.insert(alpha_pool.end(), bmp.alpha_coverage,
                                      bmp.alpha_coverage + byte_cnt);
                    run.quads.push_back(q);
                    run.bounds = union_rect(
                        run.bounds,
                        GravityRect{q.gx, q.gy, static_cast<float>(q.w), static_cast<float>(q.h)});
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
        const float px_w = std::max(1.0F, (char_adv * kSpaceWidthScale) / kBitmapCols);
        const float px_h = std::max(1.0F, glyph_h / kBitmapRows);
        PreparedGlyphQuad q{};
        q.is_bitmap_dot_glyph = true;
        q.codepoint = cp;
        q.gx = cursor_x;
        q.gy = top_y;
        q.px_w = px_w;
        q.px_h = px_h;
        run.quads.push_back(q);
        run.bounds = union_rect(
            run.bounds,
            GravityRect{cursor_x, top_y, kBitmapCols * px_w, kBitmapRows * px_h});
        cursor_x += char_adv;
    }
    return run;
}

void draw_prepared_text_run(const PixelSurface& surf,
                            const GravityPaintCommand& cmd,
                            const PreparedTextRun& run,
                            const std::vector<uint8_t>& alpha_pool,
                            const GravityRect& scissor,
                            bool use_simd) noexcept {
    if (run.quads.empty() || cmd.color.a == 0U) return;
    const float sx0 = static_cast<float>(surf.origin_x);
    const float sy0 = static_cast<float>(surf.origin_y);
    const float sx1 = static_cast<float>(surf.origin_x + static_cast<int32_t>(surf.width));
    const float sy1 = static_cast<float>(surf.origin_y + static_cast<int32_t>(surf.height));

    for (const PreparedGlyphQuad& q : run.quads) {
        if (!q.is_bitmap_dot_glyph) {
            const int ix0 = static_cast<int>(std::max({sx0, scissor.x, q.gx}));
            const int iy0 = static_cast<int>(std::max({sy0, scissor.y, q.gy}));
            const int ix1 =
                static_cast<int>(std::min({sx1, scissor.x + scissor.width, q.gx + static_cast<float>(q.w)}));
            const int iy1 =
                static_cast<int>(std::min({sy1, scissor.y + scissor.height, q.gy + static_cast<float>(q.h)}));
            if (ix0 >= ix1 || iy0 >= iy1) continue;
            const int gx_i = static_cast<int>(q.gx);
            const int gy_i = static_cast<int>(q.gy);
            const size_t row_w = static_cast<size_t>(ix1 - ix0);
            for (int py = iy0; py < iy1; ++py) {
                const uint32_t by = static_cast<uint32_t>(py - gy_i);
                const uint32_t bx0 = static_cast<uint32_t>(ix0 - gx_i);
                const uint8_t* cov_ptr =
                    alpha_pool.data() + q.alpha_offset + static_cast<size_t>(by) * q.w + bx0;
                dispatch_blend_alpha_mask_span(
                    surface_pixel_ptr(surf, ix0, py), cov_ptr, row_w, cmd.color, use_simd);
            }
        } else {
            const GravityRect glyph_rect{q.gx, q.gy, kBitmapCols * q.px_w, kBitmapRows * q.px_h};
            const GravityRect hit = intersect_rect(glyph_rect, scissor);
            if (hit.width <= 0.0F || hit.height <= 0.0F) continue;
            const auto rows = glyph_rows_for_char(static_cast<uint8_t>(q.codepoint <= 0x7FU ? q.codepoint : '?'));
            for (int r = 0; r < 7; ++r) {
                for (int c = 0; c < 5; ++c) {
                    if ((rows[static_cast<size_t>(r)] & (1U << (4 - c))) != 0U) {
                        const GravityRect dot{q.gx + static_cast<float>(c) * q.px_w,
                                              q.gy + static_cast<float>(r) * q.px_h,
                                              q.px_w, q.px_h};
                        fill_rect_aa(surf, dot, GravityCssCornerRadii{}, cmd.color, scissor, use_simd);
                    }
                }
            }
        }
    }
}

void composite_opacity_surface(const PixelSurface& dst,
                               const PixelSurface& src,
                               const GravityRect& clip,
                               float opacity,
                               bool use_simd) noexcept {
    if (opacity <= 0.0F) return;
    const GravityRect src_rect{
        static_cast<float>(src.origin_x), static_cast<float>(src.origin_y),
        static_cast<float>(src.width), static_cast<float>(src.height)};
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(dst, src_rect, clip, ix0, iy0, ix1, iy1)) return;
    const size_t row_w = static_cast<size_t>(ix1 - ix0);
    for (int py = iy0; py < iy1; ++py) {
        dispatch_blend_rgba_span(surface_pixel_ptr(dst, ix0, py),
                                 surface_pixel_ptr(src, ix0, py),
                                 row_w, opacity, use_simd);
    }
}

struct PreparedCommand {
    GravityPaintCommand cmd{};
    GravityRect active_clip{};
    GravityRect bounds{};
    int32_t match_idx = -1;
    uint32_t text_idx = UINT32_MAX;
    bool subtree_has_transform = false;
};

struct PreparedScene {
    std::vector<PreparedCommand> cmds;
    std::vector<PreparedTextRun> text_runs;
    std::vector<uint8_t> glyph_alpha_pool;
};

GravityRect command_drawable_bounds(const GravityPaintCommand& cmd,
                                    const GravityRect& active_clip,
                                    const PreparedTextRun* text_run) noexcept {
    switch (cmd.kind) {
        case GRAVITY_PAINT_BOX_SHADOW: {
            if (!cmd.box_shadow.has_shadow || cmd.box_shadow.color.a == 0U) return GravityRect{};
            const float expand = cmd.box_shadow.spread_px + cmd.box_shadow.blur_px;
            const GravityRect raw{
                cmd.rect.x + cmd.box_shadow.offset_x_px - expand,
                cmd.rect.y + cmd.box_shadow.offset_y_px - expand,
                std::max(0.0F, cmd.rect.width + 2.0F * expand),
                std::max(0.0F, cmd.rect.height + 2.0F * expand)};
            return intersect_rect(raw, active_clip);
        }
        case GRAVITY_PAINT_FILL_RECT:
            if (cmd.color.a == 0U) return GravityRect{};
            return intersect_rect(cmd.rect, active_clip);
        case GRAVITY_PAINT_LINEAR_GRADIENT:
            if (!cmd.gradient.has_gradient || cmd.gradient.stop_count < 2U) return GravityRect{};
            return intersect_rect(cmd.rect, active_clip);
        case GRAVITY_PAINT_DRAW_IMAGE:
            if (cmd.image_rgba == nullptr || cmd.image_width == 0U || cmd.image_height == 0U) {
                return GravityRect{};
            }
            return intersect_rect(cmd.rect, active_clip);
        case GRAVITY_PAINT_STROKE_BORDER: {
            GravityRect b{};
            if (cmd.border_styles[0] != GRAVITY_BORDER_NONE && cmd.border_widths.top > 0.0F) {
                b = union_rect(b, GravityRect{cmd.rect.x, cmd.rect.y, cmd.rect.width, cmd.border_widths.top});
            }
            if (cmd.border_styles[1] != GRAVITY_BORDER_NONE && cmd.border_widths.right > 0.0F) {
                b = union_rect(b, GravityRect{cmd.rect.x + cmd.rect.width - cmd.border_widths.right,
                                              cmd.rect.y, cmd.border_widths.right, cmd.rect.height});
            }
            if (cmd.border_styles[2] != GRAVITY_BORDER_NONE && cmd.border_widths.bottom > 0.0F) {
                b = union_rect(b, GravityRect{cmd.rect.x, cmd.rect.y + cmd.rect.height - cmd.border_widths.bottom,
                                              cmd.rect.width, cmd.border_widths.bottom});
            }
            if (cmd.border_styles[3] != GRAVITY_BORDER_NONE && cmd.border_widths.left > 0.0F) {
                b = union_rect(b, GravityRect{cmd.rect.x, cmd.rect.y, cmd.border_widths.left, cmd.rect.height});
            }
            return intersect_rect(b, active_clip);
        }
        case GRAVITY_PAINT_DRAW_TEXT:
            if (text_run == nullptr) return GravityRect{};
            return intersect_rect(text_run->bounds, active_clip);
        default:
            return GravityRect{};
    }
}

PreparedScene prepare_scene(const GravityDisplayList* list,
                            const GravityRect& base_clip,
                            const GravityRasterizeOptions* opts) {
    PreparedScene scene;
    const size_t n = gravity_display_list_command_count(list);
    scene.cmds.resize(n);

    std::vector<GravityRect> clip_stack{base_clip};
    struct LayerEntry {
        GravityPaintOpKind push_kind = GRAVITY_PAINT_PUSH_OPACITY;
        size_t push_idx = 0U;
    };
    std::vector<LayerEntry> layer_stack;

    for (size_t i = 0U; i < n; ++i) {
        GravityPaintCommand cmd{};
        gravity_display_list_get_command(list, i, &cmd);
        PreparedCommand& pc = scene.cmds[i];
        pc.cmd = cmd;
        pc.active_clip = clip_stack.back();

        switch (cmd.kind) {
            case GRAVITY_PAINT_PUSH_CLIP:
                clip_stack.push_back(intersect_rect(clip_stack.back(), cmd.rect));
                break;
            case GRAVITY_PAINT_POP_CLIP:
                if (clip_stack.size() > 1U) clip_stack.pop_back();
                break;
            case GRAVITY_PAINT_PUSH_OPACITY:
                layer_stack.push_back(LayerEntry{GRAVITY_PAINT_PUSH_OPACITY, i});
                break;
            case GRAVITY_PAINT_POP_OPACITY:
                if (!layer_stack.empty() && layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_OPACITY) {
                    const size_t pidx = layer_stack.back().push_idx;
                    layer_stack.pop_back();
                    scene.cmds[pidx].match_idx = static_cast<int32_t>(i);
                    pc.match_idx = static_cast<int32_t>(pidx);
                    if (!layer_stack.empty()) {
                        const size_t parent_idx = layer_stack.back().push_idx;
                        scene.cmds[parent_idx].bounds =
                            union_rect(scene.cmds[parent_idx].bounds, scene.cmds[pidx].bounds);
                        if (scene.cmds[pidx].subtree_has_transform) {
                            scene.cmds[parent_idx].subtree_has_transform = true;
                        }
                    }
                }
                break;
            case GRAVITY_PAINT_PUSH_TRANSFORM:
                for (const LayerEntry& le : layer_stack) {
                    scene.cmds[le.push_idx].subtree_has_transform = true;
                }
                layer_stack.push_back(LayerEntry{GRAVITY_PAINT_PUSH_TRANSFORM, i});
                break;
            case GRAVITY_PAINT_POP_TRANSFORM:
                if (!layer_stack.empty() && layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_TRANSFORM) {
                    const size_t pidx = layer_stack.back().push_idx;
                    layer_stack.pop_back();
                    scene.cmds[pidx].match_idx = static_cast<int32_t>(i);
                    pc.match_idx = static_cast<int32_t>(pidx);
                    if (!layer_stack.empty()) {
                        scene.cmds[layer_stack.back().push_idx].bounds =
                            union_rect(scene.cmds[layer_stack.back().push_idx].bounds,
                                       scene.cmds[pidx].bounds);
                    }
                }
                break;
            case GRAVITY_PAINT_DRAW_TEXT: {
                PreparedTextRun tr = prepare_text_run(cmd, opts, scene.glyph_alpha_pool);
                const uint32_t tidx = static_cast<uint32_t>(scene.text_runs.size());
                scene.text_runs.push_back(std::move(tr));
                pc.text_idx = tidx;
                pc.bounds = command_drawable_bounds(cmd, pc.active_clip, &scene.text_runs[tidx]);
                for (const LayerEntry& le : layer_stack) {
                    scene.cmds[le.push_idx].bounds =
                        union_rect(scene.cmds[le.push_idx].bounds, pc.bounds);
                }
                break;
            }
            default:
                pc.bounds = command_drawable_bounds(cmd, pc.active_clip, nullptr);
                for (const LayerEntry& le : layer_stack) {
                    scene.cmds[le.push_idx].bounds =
                        union_rect(scene.cmds[le.push_idx].bounds, pc.bounds);
                }
                break;
        }
    }
    return scene;
}

void draw_single_command(const PixelSurface& surf,
                         const PreparedCommand& pc,
                         const PreparedScene& scene,
                         const GravityRect& scissor,
                         bool use_simd) noexcept {
    switch (pc.cmd.kind) {
        case GRAVITY_PAINT_BOX_SHADOW:
            draw_box_shadow_aa(surf, pc.cmd, scissor, use_simd);
            break;
        case GRAVITY_PAINT_FILL_RECT:
            fill_rect_aa(surf, pc.cmd.rect, pc.cmd.radii, pc.cmd.color, scissor, use_simd);
            break;
        case GRAVITY_PAINT_LINEAR_GRADIENT:
            fill_linear_gradient_aa(surf, pc.cmd, scissor, use_simd);
            break;
        case GRAVITY_PAINT_DRAW_IMAGE:
            draw_image_bilinear(surf, pc.cmd, scissor);
            break;
        case GRAVITY_PAINT_STROKE_BORDER: {
            const GravityPaintCommand& cmd = pc.cmd;
            const GravityRect top_r{cmd.rect.x, cmd.rect.y, cmd.rect.width, cmd.border_widths.top};
            const GravityRect right_r{cmd.rect.x + cmd.rect.width - cmd.border_widths.right,
                                      cmd.rect.y, cmd.border_widths.right, cmd.rect.height};
            const GravityRect bot_r{
                cmd.rect.x, cmd.rect.y + cmd.rect.height - cmd.border_widths.bottom,
                cmd.rect.width, cmd.border_widths.bottom};
            const GravityRect left_r{cmd.rect.x, cmd.rect.y, cmd.border_widths.left, cmd.rect.height};
            stroke_styled_edge(surf, top_r, cmd.border_styles[0], cmd.border_colors[0], true, scissor, use_simd);
            stroke_styled_edge(surf, right_r, cmd.border_styles[1], cmd.border_colors[1], false, scissor, use_simd);
            stroke_styled_edge(surf, bot_r, cmd.border_styles[2], cmd.border_colors[2], true, scissor, use_simd);
            stroke_styled_edge(surf, left_r, cmd.border_styles[3], cmd.border_colors[3], false, scissor, use_simd);
            break;
        }
        case GRAVITY_PAINT_DRAW_TEXT:
            if (pc.text_idx < scene.text_runs.size()) {
                draw_prepared_text_run(
                    surf, pc.cmd, scene.text_runs[pc.text_idx], scene.glyph_alpha_pool, scissor, use_simd);
            }
            break;
        default:
            break;
    }
}

void rasterize_tile_batch(const PixelSurface& dst,
                          const PreparedScene& scene,
                          size_t start_idx,
                          size_t end_idx,
                          const GravityRect& batch_bounds,
                          bool use_simd,
                          const GravityJobSystemPort& job_sys) {
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    const GravityRect full_dst{
        static_cast<float>(dst.origin_x), static_cast<float>(dst.origin_y),
        static_cast<float>(dst.width), static_cast<float>(dst.height)};
    if (!compute_clipped_bounds(dst, batch_bounds, full_dst, bx0, by0, bx1, by1)) {
        return;
    }

    const int32_t tx0 = (bx0 - dst.origin_x) / kTileSize;
    const int32_t ty0 = (by0 - dst.origin_y) / kTileSize;
    const int32_t tx1 = ((bx1 - 1 - dst.origin_x) / kTileSize) + 1;
    const int32_t ty1 = ((by1 - 1 - dst.origin_y) / kTileSize) + 1;
    const int32_t tiles_x = tx1 - tx0;
    const int32_t tiles_y = ty1 - ty0;
    if (tiles_x <= 0 || tiles_y <= 0) {
        return;
    }
    const size_t total_tiles = static_cast<size_t>(tiles_x) * static_cast<size_t>(tiles_y);

    struct BatchTaskCtx {
        const PixelSurface& dst;
        const PreparedScene& scene;
        size_t start_idx;
        size_t end_idx;
        int32_t tx0;
        int32_t ty0;
        int32_t tiles_x;
        bool use_simd;
    } ctx{dst, scene, start_idx, end_idx, tx0, ty0, tiles_x, use_simd};

    auto run_range = [](size_t t_start, size_t t_end, uint32_t /*worker_idx*/, void* raw_ctx) {
        const auto* c = static_cast<const BatchTaskCtx*>(raw_ctx);
        /* Stack-resident 16 KiB buffer handles 1-level opacity with ZERO heap allocations */
        std::array<uint8_t, kTileStackBufferBytes> stack_layer0{};
        std::vector<std::vector<uint8_t>> deep_layers;

        struct ActiveTileOpacity {
            PixelSurface surface{};
            float opacity = 1.0F;
        };
        std::vector<ActiveTileOpacity> opacity_stack;

        for (size_t ti = t_start; ti < t_end; ++ti) {
            const int32_t tx = c->tx0 + static_cast<int32_t>(ti % static_cast<size_t>(c->tiles_x));
            const int32_t ty = c->ty0 + static_cast<int32_t>(ti / static_cast<size_t>(c->tiles_x));
            const int32_t x0 = c->dst.origin_x + tx * kTileSize;
            const int32_t y0 = c->dst.origin_y + ty * kTileSize;
            const uint32_t tw = static_cast<uint32_t>(
                std::min(x0 + kTileSize, c->dst.origin_x + static_cast<int32_t>(c->dst.width)) - x0);
            const uint32_t th = static_cast<uint32_t>(
                std::min(y0 + kTileSize, c->dst.origin_y + static_cast<int32_t>(c->dst.height)) - y0);
            const GravityRect tile_rect{
                static_cast<float>(x0), static_cast<float>(y0),
                static_cast<float>(tw), static_cast<float>(th)};
            const size_t tile_bytes = static_cast<size_t>(tw) * static_cast<size_t>(th) * kRgbaBytesPerPixel;
            opacity_stack.clear();

            auto active_surf = [&]() -> PixelSurface {
                return opacity_stack.empty() ? c->dst : opacity_stack.back().surface;
            };

            for (size_t ci = c->start_idx; ci < c->end_idx; ++ci) {
                const PreparedCommand& pc = c->scene.cmds[ci];
                if (pc.cmd.kind == GRAVITY_PAINT_PUSH_OPACITY) {
                    const GravityRect hit = intersect_rect(tile_rect, pc.bounds);
                    if (hit.width <= 0.0F || hit.height <= 0.0F) {
                        if (pc.match_idx > static_cast<int32_t>(ci)) {
                            ci = static_cast<size_t>(pc.match_idx);
                        }
                        continue;
                    }
                    uint8_t* layer_ptr = nullptr;
                    if (opacity_stack.empty()) {
                        layer_ptr = stack_layer0.data();
                    } else {
                        const size_t d_idx = opacity_stack.size() - 1U;
                        if (deep_layers.size() <= d_idx) deep_layers.resize(d_idx + 1U);
                        if (deep_layers[d_idx].size() < tile_bytes) deep_layers[d_idx].resize(tile_bytes);
                        layer_ptr = deep_layers[d_idx].data();
                    }
                    std::memset(layer_ptr, 0, tile_bytes);
                    ActiveTileOpacity layer{};
                    layer.opacity = std::clamp(pc.cmd.opacity, 0.0F, 1.0F);
                    layer.surface = PixelSurface{layer_ptr, x0, y0, tw, th, tw};
                    opacity_stack.push_back(layer);
                    continue;
                }
                if (pc.cmd.kind == GRAVITY_PAINT_POP_OPACITY) {
                    if (!opacity_stack.empty()) {
                        const ActiveTileOpacity top = opacity_stack.back();
                        opacity_stack.pop_back();
                        const GravityRect tile_clip = intersect_rect(pc.active_clip, tile_rect);
                        composite_opacity_surface(
                            active_surf(), top.surface, tile_clip, top.opacity, c->use_simd);
                    }
                    continue;
                }
                const GravityRect hit = intersect_rect(tile_rect, pc.bounds);
                if (hit.width <= 0.0F || hit.height <= 0.0F) {
                    continue;
                }
                const GravityRect tile_clip = intersect_rect(pc.active_clip, tile_rect);
                draw_single_command(active_surf(), pc, c->scene, tile_clip, c->use_simd);
            }
        }
    };

    const uint32_t workers =
        (job_sys.worker_count != nullptr) ? job_sys.worker_count(job_sys.port_ctx) : 1U;
    if (job_sys.parallel_for != nullptr && workers > 1U && total_tiles >= kParallelMinTiles) {
        job_sys.parallel_for(total_tiles, 1U, run_range, &ctx, job_sys.port_ctx);
    } else {
        run_range(0U, total_tiles, 0U, &ctx);
    }
}

GravityRect compute_transformed_dst_bounds(const GravityRect& src_bounds,
                                           const GravityCssTransform2D& xf,
                                           const GravityRect& origin_rect) noexcept {
    if (src_bounds.width <= 0.0F || src_bounds.height <= 0.0F) return GravityRect{};
    const float ox = origin_rect.x + origin_rect.width * kHalf;
    const float oy = origin_rect.y + origin_rect.height * kHalf;
    const float sx[2]{src_bounds.x - kTransformMarginPx, src_bounds.x + src_bounds.width + kTransformMarginPx};
    const float sy[2]{src_bounds.y - kTransformMarginPx, src_bounds.y + src_bounds.height + kTransformMarginPx};
    float min_x = 0.0F, min_y = 0.0F, max_x = 0.0F, max_y = 0.0F;
    bool first = true;
    for (float y : sy) {
        for (float x : sx) {
            const float dx = x - ox;
            const float dy = y - oy;
            const float tx = ox + xf.tx + xf.a * dx + xf.b * dy;
            const float ty = oy + xf.ty + xf.c * dx + xf.d * dy;
            if (first) {
                min_x = max_x = tx;
                min_y = max_y = ty;
                first = false;
            } else {
                min_x = std::min(min_x, tx);
                min_y = std::min(min_y, ty);
                max_x = std::max(max_x, tx);
                max_y = std::max(max_y, ty);
            }
        }
    }
    return GravityRect{std::floor(min_x), std::floor(min_y),
                       std::max(0.0F, std::ceil(max_x) - std::floor(min_x)),
                       std::max(0.0F, std::ceil(max_y) - std::floor(min_y))};
}

void composite_transform_tiled(const PixelSurface& parent,
                               const std::vector<uint8_t>& layer_rgba,
                               const GravityCssTransform2D& xf,
                               const GravityRect& origin_rect,
                               const GravityRect& src_bounds,
                               const GravityRect& clip,
                               const GravityJobSystemPort& job_sys) {
    const float det = xf.a * xf.d - xf.b * xf.c;
    if (std::fabs(det) <= kDetEps) return;
    const float inv_det = 1.0F / det;
    const float ox = origin_rect.x + origin_rect.width * kHalf;
    const float oy = origin_rect.y + origin_rect.height * kHalf;
    const GravityRect full{
        static_cast<float>(parent.origin_x), static_cast<float>(parent.origin_y),
        static_cast<float>(parent.width), static_cast<float>(parent.height)};
    const GravityRect dst_rect =
        intersect_rect(intersect_rect(full, clip),
                       compute_transformed_dst_bounds(src_bounds, xf, origin_rect));
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    if (!compute_clipped_bounds(parent, dst_rect, clip, bx0, by0, bx1, by1)) return;

    const int32_t tx0 = (bx0 - parent.origin_x) / kTileSize;
    const int32_t ty0 = (by0 - parent.origin_y) / kTileSize;
    const int32_t tx1 = ((bx1 - 1 - parent.origin_x) / kTileSize) + 1;
    const int32_t ty1 = ((by1 - 1 - parent.origin_y) / kTileSize) + 1;
    const int32_t tiles_x = tx1 - tx0;
    const size_t total_tiles =
        static_cast<size_t>(tiles_x) * static_cast<size_t>(ty1 - ty0);
    const bool pure_translate =
        (std::fabs(xf.a - 1.0F) <= kDetEps && std::fabs(xf.d - 1.0F) <= kDetEps &&
         std::fabs(xf.b) <= kDetEps && std::fabs(xf.c) <= kDetEps);

    struct WarpCtx {
        const PixelSurface& parent;
        const std::vector<uint8_t>& layer_rgba;
        GravityCssTransform2D xf;
        float inv_det;
        float ox;
        float oy;
        bool pure_translate;
        int bx0;
        int by0;
        int bx1;
        int by1;
        int32_t tx0;
        int32_t ty0;
        int32_t tiles_x;
    } wctx{parent, layer_rgba, xf, inv_det, ox, oy, pure_translate,
           bx0, by0, bx1, by1, tx0, ty0, tiles_x};

    auto run_warp = [](size_t t_start, size_t t_end, uint32_t /*worker*/, void* raw) {
        const auto* c = static_cast<const WarpCtx*>(raw);
        for (size_t ti = t_start; ti < t_end; ++ti) {
            const int32_t tx = c->tx0 + static_cast<int32_t>(ti % static_cast<size_t>(c->tiles_x));
            const int32_t ty = c->ty0 + static_cast<int32_t>(ti / static_cast<size_t>(c->tiles_x));
            const int px0 = std::max(c->bx0, c->parent.origin_x + tx * kTileSize);
            const int py0 = std::max(c->by0, c->parent.origin_y + ty * kTileSize);
            const int px1 = std::min(c->bx1, c->parent.origin_x + (tx + 1) * kTileSize);
            const int py1 = std::min(c->by1, c->parent.origin_y + (ty + 1) * kTileSize);
            for (int py = py0; py < py1; ++py) {
                for (int px = px0; px < px1; ++px) {
                    float sx = 0.0F;
                    float sy = 0.0F;
                    if (c->pure_translate) {
                        sx = static_cast<float>(px) - c->xf.tx;
                        sy = static_cast<float>(py) - c->xf.ty;
                    } else {
                        const float rx = (static_cast<float>(px) + kHalf) - c->ox - c->xf.tx;
                        const float ry = (static_cast<float>(py) + kHalf) - c->oy - c->xf.ty;
                        sx = c->ox + (c->xf.d * rx - c->xf.c * ry) * c->inv_det - kHalf;
                        sy = c->oy + (-c->xf.b * rx + c->xf.a * ry) * c->inv_det - kHalf;
                    }
                    if (sx < 0.0F || sy < 0.0F ||
                        sx > static_cast<float>(c->parent.width - 1U) ||
                        sy > static_cast<float>(c->parent.height - 1U)) {
                        continue;
                    }
                    const int ix = static_cast<int>(std::lround(sx));
                    const int iy = static_cast<int>(std::lround(sy));
                    const size_t sidx =
                        (static_cast<size_t>(iy) * c->parent.width + static_cast<size_t>(ix)) *
                        kRgbaBytesPerPixel;
                    const uint8_t sa = c->layer_rgba[sidx + 3U];
                    if (sa == 0U) continue;
                    const GravityCssColor src{
                        c->layer_rgba[sidx + 0U], c->layer_rgba[sidx + 1U],
                        c->layer_rgba[sidx + 2U], sa};
                    gravity::paint_internal::blend_pixel_scalar(
                        surface_pixel_ptr(c->parent, px, py), src, 1.0F);
                }
            }
        }
    };

    const uint32_t workers =
        (job_sys.worker_count != nullptr) ? job_sys.worker_count(job_sys.port_ctx) : 1U;
    if (job_sys.parallel_for != nullptr && workers > 1U && total_tiles >= kParallelMinTiles) {
        job_sys.parallel_for(total_tiles, 1U, run_warp, &wctx, job_sys.port_ctx);
    } else {
        run_warp(0U, total_tiles, 0U, &wctx);
    }
}

void rasterize_range(const PixelSurface& dst,
                     const PreparedScene& scene,
                     size_t start_idx,
                     size_t end_idx,
                     bool use_simd,
                     const GravityJobSystemPort& job_sys) {
    size_t seg_start = start_idx;
    size_t op_depth = 0U;
    GravityRect seg_bounds{};

    auto flush_seg = [&](size_t seg_end) {
        if (seg_start < seg_end && seg_bounds.width > 0.0F && seg_bounds.height > 0.0F) {
            rasterize_tile_batch(dst, scene, seg_start, seg_end, seg_bounds, use_simd, job_sys);
        }
        seg_start = seg_end;
        seg_bounds = GravityRect{};
    };

    for (size_t i = start_idx; i < end_idx; ++i) {
        const PreparedCommand& pc = scene.cmds[i];
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_OPACITY && op_depth == 0U) {
            if (pc.subtree_has_transform && pc.match_idx > static_cast<int32_t>(i)) {
                flush_seg(i);
                const size_t pop_idx = static_cast<size_t>(pc.match_idx);
                if (pc.bounds.width > 0.0F && pc.bounds.height > 0.0F) {
                    std::vector<uint8_t> off(
                        static_cast<size_t>(dst.width) * static_cast<size_t>(dst.height) *
                            kRgbaBytesPerPixel,
                        0U);
                    const PixelSurface off_surf{off.data(), 0, 0, dst.width, dst.height, dst.width};
                    rasterize_range(off_surf, scene, i + 1U, pop_idx, use_simd, job_sys);
                    composite_opacity_surface(dst, off_surf, scene.cmds[pop_idx].active_clip,
                                              std::clamp(pc.cmd.opacity, 0.0F, 1.0F), use_simd);
                }
                i = pop_idx;
                seg_start = pop_idx + 1U;
                seg_bounds = GravityRect{};
                continue;
            }
            ++op_depth;
            seg_bounds = union_rect(seg_bounds, pc.bounds);
            continue;
        }
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_OPACITY) {
            ++op_depth;
            continue;
        }
        if (pc.cmd.kind == GRAVITY_PAINT_POP_OPACITY) {
            if (op_depth > 0U) --op_depth;
            continue;
        }
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_TRANSFORM) {
            flush_seg(i);
            if (pc.match_idx > static_cast<int32_t>(i)) {
                const size_t pop_idx = static_cast<size_t>(pc.match_idx);
                if (pc.bounds.width > 0.0F && pc.bounds.height > 0.0F) {
                    std::vector<uint8_t> off(
                        static_cast<size_t>(dst.width) * static_cast<size_t>(dst.height) *
                            kRgbaBytesPerPixel,
                        0U);
                    const PixelSurface off_surf{off.data(), 0, 0, dst.width, dst.height, dst.width};
                    rasterize_range(off_surf, scene, i + 1U, pop_idx, use_simd, job_sys);
                    composite_transform_tiled(
                        dst, off, pc.cmd.transform, pc.cmd.rect, pc.bounds,
                        scene.cmds[pop_idx].active_clip, job_sys);
                }
                i = pop_idx;
                seg_start = pop_idx + 1U;
                seg_bounds = GravityRect{};
                continue;
            }
        }
        if (op_depth == 0U) {
            seg_bounds = union_rect(seg_bounds, pc.bounds);
        }
    }
    flush_seg(end_idx);
}

} /* namespace */

namespace gravity::paint_internal {

void blend_pixel_scalar(uint8_t* dst, GravityCssColor src, float coverage) noexcept {
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float a_s = (static_cast<float>(src.a) / max_c) * std::clamp(coverage, 0.0F, 1.0F);
    if (a_s <= kAlphaEps) return;
    if (a_s >= kOpaqueAlphaThreshold) {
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

} /* namespace gravity::paint_internal */

extern "C" {

bool gravity_paint_cpu_has_avx2(void) {
    return cpu_has_avx2_cached();
}

bool gravity_paint_cpu_has_neon(void) {
    return cpu_has_neon_cached();
}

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

    const PreparedScene scene = prepare_scene(list, base_clip, opts);
    if (scene.cmds.empty()) {
        return GRAVITY_OK;
    }

    const PixelSurface dst{fb->rgba.data(), 0, 0, fb->width, fb->height, fb->width};
    const bool use_simd = (opts == nullptr) || !opts->disable_simd;
    const GravityJobSystemPort job_sys = (opts != nullptr) ? opts->job_system : GravityJobSystemPort{};
    rasterize_range(dst, scene, 0U, scene.cmds.size(), use_simd, job_sys);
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
