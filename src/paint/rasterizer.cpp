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
constexpr float kAaWidth = 0.5F; /* Exact half-pixel SDF ramp: coverage = 0.5 at sd = 0. */
constexpr float kOpaqueAlphaThreshold = 0.999F;
constexpr float kBitmapCols = 5.0F;
constexpr float kBitmapRows = 7.0F;
constexpr float kPiFloat = 3.14159265358979323846F;
constexpr float kTwoPiFloat = 2.0F * kPiFloat;
constexpr float kHalfCircleDegFloat = 180.0F;
constexpr float kFullCircleDegFloat = 360.0F;
constexpr float kSqrt2Float = 1.41421356F;
constexpr float kPercentDivisor = 100.0F;
constexpr float kAlphaEps = 1e-6F;
constexpr float kDetEps = 1e-6F;
constexpr float kPerspWMin = 1e-4F;
constexpr float kDashPeriodMult = 4.0F;
constexpr float kDashDutyMult = 2.5F;
constexpr float kDotPeriodMult = 2.0F;
constexpr float kDoubleThird = 1.0F / 3.0F;
constexpr float kSpaceWidthScale = 0.85F;
constexpr float kTransformMarginPx = 2.0F;
constexpr float kBlurSigmaRadiusMult = 2.5F;
constexpr int kBlurMaxRadiusPx = 64;
constexpr float kLumaR = 0.2126F;
constexpr float kLumaG = 0.7152F;
constexpr float kLumaB = 0.0722F;
constexpr float kSoftLightLowThresh = 0.25F;
constexpr float kSoftLightCoeffA = 16.0F;
constexpr float kSoftLightCoeffB = 12.0F;
constexpr float kSoftLightCoeffC = 4.0F;
constexpr float kSmoothstepC1 = 3.0F;
constexpr float kSmoothstepC2 = 2.0F;
constexpr float kTextDecMinThickPx = 1.0F;
constexpr float kTextDecScaleDen = 12.0F;
constexpr float kTextDecLineThroughFrac = 0.55F;
constexpr float kTextDecUnderlineGapFrac = 0.08F;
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

struct ClipShape {
    bool is_clip_path = false;
    GravityRect rect{};
    GravityCssCornerRadii radii{};
    GravityCssClipPath clip_path{};
};

struct ClipMaskView {
    const ClipShape* shapes = nullptr;
    const uint32_t* indices = nullptr;
    size_t count = 0U;
    bool empty() const noexcept { return count == 0U || shapes == nullptr || indices == nullptr; }
};

float clip_path_aa_coverage(float fcx,
                              float fcy,
                              const GravityRect& r,
                              const GravityCssClipPath& cp) noexcept {
    if (cp.kind == GRAVITY_CLIP_PATH_NONE) return 1.0F;
    if (r.width <= 0.0F || r.height <= 0.0F) return 0.0F;
    auto resolve_dim = [](float v, float basis) noexcept -> float {
        return v < 0.0F ? -v : (v * basis);
    };
    if (cp.kind == GRAVITY_CLIP_PATH_CIRCLE) {
        const float cx = r.x + cp.params[0] * r.width;
        const float cy = r.y + cp.params[1] * r.height;
        const float diag = std::hypot(r.width, r.height) / kSqrt2Float;
        const float rad = resolve_dim(cp.params[2], diag);
        const float sd = std::hypot(fcx - cx, fcy - cy) - rad;
        return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_ELLIPSE) {
        const float cx = r.x + cp.params[0] * r.width;
        const float cy = r.y + cp.params[1] * r.height;
        const float rx = std::max(kAlphaEps, resolve_dim(cp.params[2], r.width));
        const float ry = std::max(kAlphaEps, resolve_dim(cp.params[3], r.height));
        const float dx = fcx - cx;
        const float dy = fcy - cy;
        const float norm = std::hypot(dx / rx, dy / ry);
        const float grad = std::max(kAlphaEps, std::hypot(dx / (rx * rx), dy / (ry * ry)));
        const float sd = (norm > kAlphaEps) ? ((norm - 1.0F) * norm / grad) : -std::min(rx, ry);
        return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_INSET) {
        const float top = resolve_dim(cp.params[0], r.height);
        const float right = resolve_dim(cp.params[1], r.width);
        const float bottom = resolve_dim(cp.params[2], r.height);
        const float left = resolve_dim(cp.params[3], r.width);
        const GravityRect inner{r.x + left, r.y + top, std::max(0.0F, r.width - left - right),
                                std::max(0.0F, r.height - top - bottom)};
        if (inner.width <= 0.0F || inner.height <= 0.0F) return 0.0F;
        const GravityCssCornerRadii rad{cp.inset_radius, cp.inset_radius, cp.inset_radius,
                                        cp.inset_radius};
        return pixel_box_coverage(fcx, fcy, inner, rad, cp.inset_radius > 0.0F);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_POLYGON && cp.point_count >= 3U) {
        bool inside = false;
        float min_d2 = 1e30F;
        const size_t n = cp.point_count;
        for (size_t i = 0U, j = n - 1U; i < n; j = i++) {
            const float xi = r.x + resolve_dim(cp.poly_xy[i * 2U + 0U], r.width);
            const float yi = r.y + resolve_dim(cp.poly_xy[i * 2U + 1U], r.height);
            const float xj = r.x + resolve_dim(cp.poly_xy[j * 2U + 0U], r.width);
            const float yj = r.y + resolve_dim(cp.poly_xy[j * 2U + 1U], r.height);
            const bool crosses = ((yi > fcy) != (yj > fcy));
            if (crosses) {
                const float denom = (yi - yj);
                const float x_int = xj + (fcy - yj) * (xi - xj) / (denom != 0.0F ? denom : kHalf);
                if (fcx < x_int) inside = !inside;
            }
            const float ex = xi - xj;
            const float ey = yi - yj;
            const float len2 = ex * ex + ey * ey;
            float t = (len2 > kAlphaEps) ? (((fcx - xj) * ex + (fcy - yj) * ey) / len2) : 0.0F;
            t = std::clamp(t, 0.0F, 1.0F);
            const float px = xj + t * ex - fcx;
            const float py = yj + t * ey - fcy;
            min_d2 = std::min(min_d2, px * px + py * py);
        }
        const float sd = inside ? -std::sqrt(min_d2) : std::sqrt(min_d2);
        return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
    }
    return 1.0F;
}

float eval_clip_mask(float fcx, float fcy, const ClipMaskView* mask) noexcept {
    if (mask == nullptr || mask->empty()) return 1.0F;
    float cov = 1.0F;
    for (size_t i = 0U; i < mask->count; ++i) {
        const ClipShape& cs = mask->shapes[mask->indices[i]];
        if (cs.is_clip_path) {
            cov *= clip_path_aa_coverage(fcx, fcy, cs.rect, cs.clip_path);
        } else {
            cov *= pixel_box_coverage(fcx, fcy, cs.rect, cs.radii, true);
        }
        if (cov <= kAlphaEps) return 0.0F;
    }
    return cov;
}

void fill_rect_aa(const PixelSurface& surf,
                  const GravityRect& rect,
                  const GravityCssCornerRadii& radii,
                  GravityCssColor color,
                  const GravityRect& scissor,
                  bool use_simd,
                  const ClipMaskView* clip_mask = nullptr) noexcept {
    if (rect.width <= 0.0F || rect.height <= 0.0F || color.a == 0U) return;
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, rect, scissor, ix0, iy0, ix1, iy1)) return;

    const bool has_radius = (radii.top_left > 0.0F || radii.top_right > 0.0F ||
                             radii.bottom_right > 0.0F || radii.bottom_left > 0.0F);
    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    if (!has_clip_mask) {
        compute_opaque_interior_box(rect, radii, has_radius, ix0, iy0, ix1, iy1,
                                    in_x0, in_y0, in_x1, in_y1);
    }

    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kHalf;
        const bool row_has_interior = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        const int left_end = row_has_interior ? in_x0 : ix1;
        for (int px = ix0; px < left_end; ++px) {
            const float fcx = static_cast<float>(px) + kHalf;
            const float cov = pixel_box_coverage(fcx, fcy, rect, radii, has_radius) *
                              eval_clip_mask(fcx, fcy, clip_mask);
            if (cov > kAlphaEps) {
                gravity::paint_internal::blend_pixel_scalar(
                    surface_pixel_ptr(surf, px, py), color, cov);
            }
        }
        if (row_has_interior) {
            dispatch_blend_solid_span(surface_pixel_ptr(surf, in_x0, py),
                                      static_cast<size_t>(in_x1 - in_x0), color, 1.0F, use_simd);
            for (int px = in_x1; px < ix1; ++px) {
                const float fcx = static_cast<float>(px) + kHalf;
                const float cov = pixel_box_coverage(fcx, fcy, rect, radii, has_radius);
                if (cov > kAlphaEps) {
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
                        bool use_simd,
                        const ClipMaskView* clip_mask = nullptr) noexcept {
    const GravityCssBoxShadow& sh = cmd.box_shadow;
    if (!sh.has_shadow || sh.color.a == 0U) return;
    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    const float half_blur = std::max(kAaWidth, sh.blur_px * kHalf);

    if (cmd.shadow_inset) {
        if (cmd.rect.width <= 0.0F || cmd.rect.height <= 0.0F) return;
        int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
        if (!compute_clipped_bounds(surf, cmd.rect, scissor, ix0, iy0, ix1, iy1)) return;
        const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                                 cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
        const float inner_w = std::max(0.0F, cmd.rect.width - 2.0F * sh.spread_px);
        const float inner_h = std::max(0.0F, cmd.rect.height - 2.0F * sh.spread_px);
        const float inner_cx = cmd.rect.x + sh.offset_x_px + cmd.rect.width * kHalf;
        const float inner_cy = cmd.rect.y + sh.offset_y_px + cmd.rect.height * kHalf;
        const GravityCssCornerRadii inner_r{
            std::max(0.0F, cmd.radii.top_left - sh.spread_px),
            std::max(0.0F, cmd.radii.top_right - sh.spread_px),
            std::max(0.0F, cmd.radii.bottom_right - sh.spread_px),
            std::max(0.0F, cmd.radii.bottom_left - sh.spread_px)};
        for (int py = iy0; py < iy1; ++py) {
            const float fcy = static_cast<float>(py) + kHalf;
            for (int px = ix0; px < ix1; ++px) {
                const float fcx = static_cast<float>(px) + kHalf;
                const float box_cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
                if (box_cov <= kAlphaEps) continue;
                float shadow_cov = 1.0F;
                if (inner_w > 0.0F && inner_h > 0.0F) {
                    const float sd_in = sd_rounded_box(
                        fcx - inner_cx, fcy - inner_cy, inner_w * kHalf, inner_h * kHalf, inner_r);
                    const float t = std::clamp((sd_in + half_blur) / (2.0F * half_blur), 0.0F, 1.0F);
                    shadow_cov = t * t * (kSmoothstepC1 - kSmoothstepC2 * t);
                }
                const float cov = box_cov * shadow_cov * eval_clip_mask(fcx, fcy, clip_mask);
                if (cov > kAlphaEps) {
                    gravity::paint_internal::blend_pixel_scalar(
                        surface_pixel_ptr(surf, px, py), sh.color, cov);
                }
            }
        }
        return;
    }

    const float expand = std::max(0.0F, sh.spread_px) + sh.blur_px;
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

    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    if (!has_clip_mask) {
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
    }

    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
    /* CSS Backgrounds 3 §7.1.1: outer box-shadow is clipped strictly outside the element's border-box. */
    int cut_x0 = ix1, cut_y0 = iy1, cut_x1 = ix1, cut_y1 = iy1;
    compute_opaque_interior_box(cmd.rect, cmd.radii, has_radius, ix0, iy0, ix1, iy1,
                                cut_x0, cut_y0, cut_x1, cut_y1);
    const int box_x0 = std::clamp(static_cast<int>(std::floor(cmd.rect.x)) - 1, ix0, ix1);
    const int box_y0 = std::clamp(static_cast<int>(std::floor(cmd.rect.y)) - 1, iy0, iy1);
    const int box_x1 = std::clamp(static_cast<int>(std::ceil(cmd.rect.x + cmd.rect.width)) + 1, ix0, ix1);
    const int box_y1 = std::clamp(static_cast<int>(std::ceil(cmd.rect.y + cmd.rect.height)) + 1, iy0, iy1);

    auto shadow_edge_px = [&](int px, int py) noexcept {
        const float fcx = static_cast<float>(px) + kHalf;
        const float fcy = static_cast<float>(py) + kHalf;
        const float cutout_cov = 1.0F - pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
        if (cutout_cov <= kAlphaEps) return;
        const float sd = sd_rounded_box(fcx - cx, fcy - cy, hw, hh, cmd.radii);
        const float t = std::clamp((half_blur - sd) / (2.0F * half_blur), 0.0F, 1.0F);
        const float smooth_cov = t * t * (kSmoothstepC1 - kSmoothstepC2 * t) * cutout_cov *
                                 eval_clip_mask(fcx, fcy, clip_mask);
        if (smooth_cov > kAlphaEps) {
            gravity::paint_internal::blend_pixel_scalar(
                surface_pixel_ptr(surf, px, py), sh.color, smooth_cov);
        }
    };

    auto paint_edge_span = [&](int x_start, int x_end, int py, bool row_in_cut) noexcept {
        if (x_start >= x_end) return;
        if (row_in_cut) {
            const int pre_end = std::min(x_end, cut_x0);
            for (int px = x_start; px < pre_end; ++px) shadow_edge_px(px, py);
            const int post_start = std::max(x_start, cut_x1);
            for (int px = post_start; px < x_end; ++px) shadow_edge_px(px, py);
        } else {
            for (int px = x_start; px < x_end; ++px) shadow_edge_px(px, py);
        }
    };

    for (int py = iy0; py < iy1; ++py) {
        const bool row_has_core = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        const bool row_in_cut = (py >= cut_y0 && py < cut_y1 && cut_x0 < cut_x1);
        const int left_end = row_has_core ? in_x0 : ix1;
        paint_edge_span(ix0, left_end, py, row_in_cut);
        if (row_has_core) {
            if (py < box_y0 || py >= box_y1 || box_x0 >= box_x1) {
                dispatch_blend_solid_span(surface_pixel_ptr(surf, in_x0, py),
                                          static_cast<size_t>(in_x1 - in_x0), sh.color, 1.0F, use_simd);
            } else {
                const int solid_l_end = std::min(in_x1, box_x0);
                if (in_x0 < solid_l_end) {
                    dispatch_blend_solid_span(surface_pixel_ptr(surf, in_x0, py),
                                              static_cast<size_t>(solid_l_end - in_x0), sh.color, 1.0F, use_simd);
                }
                const int ov_x0 = std::max(in_x0, box_x0);
                const int ov_x1 = std::min(in_x1, box_x1);
                paint_edge_span(ov_x0, ov_x1, py, row_in_cut);
                const int solid_r_start = std::max(in_x0, box_x1);
                if (solid_r_start < in_x1) {
                    dispatch_blend_solid_span(surface_pixel_ptr(surf, solid_r_start, py),
                                              static_cast<size_t>(in_x1 - solid_r_start), sh.color, 1.0F, use_simd);
                }
            }
            paint_edge_span(in_x1, ix1, py, row_in_cut);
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
            if (grad.srgb_linear) {
                /* IEC 61966-2-1 sRGB <-> linear-light sRGB transfer functions. */
                constexpr float kInv255 = 1.0F / 255.0F;
                constexpr float kSrgbLinCutoff = 0.04045F;
                constexpr float kSrgbLinScale = 12.92F;
                constexpr float kSrgbOffset = 0.055F;
                constexpr float kSrgbGain = 1.055F;
                constexpr float kSrgbGamma = 2.4F;
                constexpr float kLinSrgbCutoff = 0.0031308F;
                auto to_lin = [](uint8_t c) noexcept -> float {
                    const float s = static_cast<float>(c) * kInv255;
                    return (s <= kSrgbLinCutoff)
                               ? (s / kSrgbLinScale)
                               : std::pow((s + kSrgbOffset) / kSrgbGain, kSrgbGamma);
                };
                auto to_srgb = [](float l) noexcept -> uint8_t {
                    const float cl = std::clamp(l, 0.0F, 1.0F);
                    const float s = (cl <= kLinSrgbCutoff)
                                        ? (cl * kSrgbLinScale)
                                        : (kSrgbGain * std::pow(cl, 1.0F / kSrgbGamma) - kSrgbOffset);
                    return static_cast<uint8_t>(std::clamp(std::lround(s * 255.0F), 0L, 255L));
                };
                const float r0 = to_lin(s0.color.r), r1 = to_lin(s1.color.r);
                const float g0 = to_lin(s0.color.g), g1 = to_lin(s1.color.g);
                const float b0 = to_lin(s0.color.b), b1 = to_lin(s1.color.b);
                return GravityCssColor{
                    to_srgb(r0 + (r1 - r0) * u),
                    to_srgb(g0 + (g1 - g0) * u),
                    to_srgb(b0 + (b1 - b0) * u),
                    static_cast<uint8_t>(std::lround(s0.color.a + (s1.color.a - s0.color.a) * u))};
            }
            return GravityCssColor{
                static_cast<uint8_t>(std::lround(s0.color.r + (s1.color.r - s0.color.r) * u)),
                static_cast<uint8_t>(std::lround(s0.color.g + (s1.color.g - s0.color.g) * u)),
                static_cast<uint8_t>(std::lround(s0.color.b + (s1.color.b - s0.color.b) * u)),
                static_cast<uint8_t>(std::lround(s0.color.a + (s1.color.a - s0.color.a) * u))};
        }
    }
    return grad.stops[last].color;
}

float wrap_repeating_t(const GravityCssGradient& grad, float t, bool repeating) noexcept {
    if (!repeating || grad.stop_count < 2U) return t;
    const float p0 = grad.stops[0].position;
    const float p1 = grad.stops[grad.stop_count - 1U].position;
    const float span = p1 - p0;
    if (span <= kAlphaEps) return std::clamp(t, 0.0F, 1.0F);
    const float r = std::fmod(t - p0, span);
    return p0 + (r < 0.0F ? r + span : r);
}

GravityCssGradient resolve_gradient_stops_for_tile(const GravityCssGradient& src,
                                                   GravityCssGradientKind kind,
                                                   float cx_pct,
                                                   float cy_pct,
                                                   const GravityRect& tile) noexcept {
    GravityCssGradient dst = src;
    if (dst.stop_count == 0U) return dst;
    bool needs_resolve = false;
    for (uint8_t i = 0U; i < dst.stop_count; ++i) {
        if (dst.stops[i].is_length_px || !dst.stops[i].has_position ||
            std::fabs(dst.stops[i].offset_px) > 0.0F) {
            needs_resolve = true;
            break;
        }
    }
    if (!needs_resolve) return dst;

    float grad_len = 1.0F;
    if (kind == GRAVITY_GRADIENT_LINEAR) {
        const float rad = dst.angle_deg * (kPiFloat / kHalfCircleDegFloat);
        const float dx = std::sin(rad);
        const float dy = -std::cos(rad);
        const float hw = tile.width * kHalf;
        const float hh = tile.height * kHalf;
        grad_len = std::max(kAlphaEps, 2.0F * (std::fabs(dx) * hw + std::fabs(dy) * hh));
    } else if (kind == GRAVITY_GRADIENT_RADIAL) {
        const float fx = cx_pct / kPercentDivisor;
        const float fy = cy_pct / kPercentDivisor;
        const float gcx = tile.x + tile.width * fx;
        const float gcy = tile.y + tile.height * fy;
        const float rx = std::max(kAlphaEps, std::max(gcx - tile.x, tile.x + tile.width - gcx) * kSqrt2Float);
        const float ry = std::max(kAlphaEps, std::max(gcy - tile.y, tile.y + tile.height - gcy) * kSqrt2Float);
        grad_len = std::max(rx, ry);
    }

    for (uint8_t i = 0U; i < dst.stop_count; ++i) {
        if (dst.stops[i].is_length_px) {
            dst.stops[i].position = dst.stops[i].position / grad_len;
            dst.stops[i].is_length_px = false;
            dst.stops[i].offset_px = 0.0F;
        } else if (std::fabs(dst.stops[i].offset_px) > 0.0F) {
            dst.stops[i].position += dst.stops[i].offset_px / grad_len;
            dst.stops[i].offset_px = 0.0F;
        }
    }
    if (!dst.stops[0].has_position) {
        dst.stops[0].position = 0.0F;
        dst.stops[0].has_position = true;
    }
    const uint8_t last = static_cast<uint8_t>(dst.stop_count - 1U);
    if (!dst.stops[last].has_position) {
        dst.stops[last].position = 1.0F;
        dst.stops[last].has_position = true;
    }
    for (uint8_t k = 0U; k < dst.stop_count; ++k) {
        if (!dst.stops[k].has_position && k > 0U && k < last) {
            uint8_t next_set = static_cast<uint8_t>(k + 1U);
            while (next_set < last && !dst.stops[next_set].has_position) ++next_set;
            const float p0 = dst.stops[k - 1U].position;
            const float p1 = dst.stops[next_set].position;
            const float span = static_cast<float>(next_set - (k - 1U));
            for (uint8_t m = k; m < next_set; ++m) {
                dst.stops[m].position = p0 + (p1 - p0) * (static_cast<float>(m - (k - 1U)) / span);
                dst.stops[m].has_position = true;
            }
        }
    }
    float max_pos = dst.stops[0].position;
    for (uint8_t k = 1U; k < dst.stop_count; ++k) {
        if (dst.stops[k].position < max_pos) {
            dst.stops[k].position = max_pos;
        } else {
            max_pos = dst.stops[k].position;
        }
    }
    return dst;
}

GravityCssColor eval_gradient_at(const GravityCssGradient& grad,
                                 GravityCssGradientKind kind,
                                 bool repeating,
                                 float cx_pct,
                                 float cy_pct,
                                 const GravityRect& tile,
                                 float px,
                                 float py) noexcept {
    float t = 0.0F;
    if (kind == GRAVITY_GRADIENT_LINEAR) {
        const float rad = grad.angle_deg * (kPiFloat / kHalfCircleDegFloat);
        const float dx = std::sin(rad);
        const float dy = -std::cos(rad);
        const float hw = tile.width * kHalf;
        const float hh = tile.height * kHalf;
        const float cx = tile.x + hw;
        const float cy = tile.y + hh;
        const float half_len = std::max(kAlphaEps, std::fabs(dx) * hw + std::fabs(dy) * hh);
        t = ((px - cx) * dx + (py - cy) * dy) / (2.0F * half_len) + kHalf;
    } else if (kind == GRAVITY_GRADIENT_RADIAL) {
        const float fx = cx_pct / kPercentDivisor;
        const float fy = cy_pct / kPercentDivisor;
        const float gcx = tile.x + tile.width * fx;
        const float gcy = tile.y + tile.height * fy;
        const float rx = std::max(kAlphaEps, std::max(gcx - tile.x, tile.x + tile.width - gcx) * kSqrt2Float);
        const float ry = std::max(kAlphaEps, std::max(gcy - tile.y, tile.y + tile.height - gcy) * kSqrt2Float);
        t = std::hypot((px - gcx) / rx, (py - gcy) / ry);
    } else {
        const float fx = cx_pct / kPercentDivisor;
        const float fy = cy_pct / kPercentDivisor;
        const float gcx = tile.x + tile.width * fx;
        const float gcy = tile.y + tile.height * fy;
        float ang = std::atan2(px - gcx, -(py - gcy));
        if (ang < 0.0F) ang += kTwoPiFloat;
        float norm = ang / kTwoPiFloat - (grad.angle_deg / kFullCircleDegFloat);
        norm -= std::floor(norm);
        t = norm;
    }
    return sample_gradient_stop(grad, wrap_repeating_t(grad, t, repeating));
}

bool compute_gradient_tile_pos(const GravityPaintCommand& cmd,
                               float fcx,
                               float fcy,
                               const GravityRect& base_tile,
                               float& out_lx,
                               float& out_ly) noexcept {
    const float rel_x = fcx - base_tile.x;
    const float rel_y = fcy - base_tile.y;
    const bool rep_x = (cmd.bg_repeat == GRAVITY_BG_REPEAT || cmd.bg_repeat == GRAVITY_BG_REPEAT_X);
    const bool rep_y = (cmd.bg_repeat == GRAVITY_BG_REPEAT || cmd.bg_repeat == GRAVITY_BG_REPEAT_Y);
    if (!rep_x && (rel_x < 0.0F || rel_x >= base_tile.width)) return false;
    if (!rep_y && (rel_y < 0.0F || rel_y >= base_tile.height)) return false;
    auto wrap_axis = [](float v, float s, bool rep) noexcept -> float {
        if (!rep || s <= kAlphaEps) return v;
        const float m = std::fmod(v, s);
        return m < 0.0F ? m + s : m;
    };
    out_lx = base_tile.x + wrap_axis(rel_x, base_tile.width, rep_x);
    out_ly = base_tile.y + wrap_axis(rel_y, base_tile.height, rep_y);
    return true;
}

void fill_gradient_aa(const PixelSurface& surf,
                      const GravityPaintCommand& cmd,
                      const GravityRect& scissor,
                      bool use_simd,
                      const ClipMaskView* clip_mask = nullptr) noexcept {
    if (!cmd.gradient.has_gradient || cmd.gradient.stop_count < 2U ||
        cmd.rect.width <= 0.0F || cmd.rect.height <= 0.0F) {
        return;
    }
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, cmd.rect, scissor, ix0, iy0, ix1, iy1)) return;

    const GravityCssGradientKind gkind =
        (cmd.kind == GRAVITY_PAINT_RADIAL_GRADIENT) ? GRAVITY_GRADIENT_RADIAL
        : (cmd.kind == GRAVITY_PAINT_CONIC_GRADIENT) ? GRAVITY_GRADIENT_CONIC
                                                     : GRAVITY_GRADIENT_LINEAR;
    const float tw = (cmd.bg_size_kind == GRAVITY_BG_SIZE_EXPLICIT && cmd.bg_size_w_px > 0.0F)
                         ? cmd.bg_size_w_px
                         : cmd.rect.width;
    const float th = (cmd.bg_size_kind == GRAVITY_BG_SIZE_EXPLICIT && cmd.bg_size_h_px > 0.0F)
                         ? cmd.bg_size_h_px
                         : cmd.rect.height;
    const float base_tx =
        cmd.bg_pos_x_is_px
            ? (cmd.rect.x + cmd.bg_pos_x_px)
            : (cmd.rect.x + (cmd.rect.width - tw) * (cmd.bg_pos_x_pct / kPercentDivisor));
    const float base_ty =
        cmd.bg_pos_y_is_px
            ? (cmd.rect.y + cmd.bg_pos_y_px)
            : (cmd.rect.y + (cmd.rect.height - th) * (cmd.bg_pos_y_pct / kPercentDivisor));
    const GravityRect base_tile{base_tx, base_ty, tw, th};
    const bool has_tiling =
        (cmd.bg_size_kind == GRAVITY_BG_SIZE_EXPLICIT || cmd.bg_repeat != GRAVITY_BG_REPEAT);
    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);

    const GravityCssGradient resolved_grad = resolve_gradient_stops_for_tile(
        cmd.gradient, gkind, cmd.gradient_cx_pct, cmd.gradient_cy_pct, base_tile);

    bool all_stops_opaque = true;
    for (uint8_t s = 0U; s < resolved_grad.stop_count; ++s) {
        if (resolved_grad.stops[s].color.a < static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)) {
            all_stops_opaque = false;
            break;
        }
    }

    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    if (!has_clip_mask && !has_tiling) {
        compute_opaque_interior_box(cmd.rect, cmd.radii, has_radius, ix0, iy0, ix1, iy1,
                                    in_x0, in_y0, in_x1, in_y1);
    }

    std::array<uint8_t, kTileStackBufferBytes> span_rgba{};

    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kHalf;
        const bool row_has_interior = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        const int left_end = row_has_interior ? in_x0 : ix1;

        for (int px = ix0; px < left_end; ++px) {
            const float fcx = static_cast<float>(px) + kHalf;
            const float cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius) *
                              eval_clip_mask(fcx, fcy, clip_mask);
            if (cov <= kAlphaEps) continue;
            float lx = fcx, ly = fcy;
            if (has_tiling && !compute_gradient_tile_pos(cmd, fcx, fcy, base_tile, lx, ly)) continue;
            const GravityCssColor col = eval_gradient_at(
                resolved_grad, gkind, cmd.gradient_repeating, cmd.gradient_cx_pct,
                cmd.gradient_cy_pct, base_tile, lx, ly);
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
                        const GravityCssColor col = eval_gradient_at(
                            resolved_grad, gkind, cmd.gradient_repeating, cmd.gradient_cx_pct,
                            cmd.gradient_cy_pct, base_tile, fcx, fcy);
                        uint8_t* p = dst + static_cast<size_t>(k) * kRgbaBytesPerPixel;
                        p[0] = col.r; p[1] = col.g; p[2] = col.b; p[3] = col.a;
                    }
                } else {
                    for (int k = 0; k < chunk_px; ++k) {
                        const float fcx = static_cast<float>(cur_x + k) + kHalf;
                        const GravityCssColor col = eval_gradient_at(
                            resolved_grad, gkind, cmd.gradient_repeating, cmd.gradient_cx_pct,
                            cmd.gradient_cy_pct, base_tile, fcx, fcy);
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
                if (cov <= kAlphaEps) continue;
                const GravityCssColor col = eval_gradient_at(
                    cmd.gradient, gkind, cmd.gradient_repeating, cmd.gradient_cx_pct,
                    cmd.gradient_cy_pct, base_tile, fcx, fcy);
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
                        bool use_simd,
                        const ClipMaskView* clip_mask = nullptr) noexcept {
    if (bstyle == GRAVITY_BORDER_NONE || bstyle == GRAVITY_BORDER_HIDDEN ||
        edge_rect.width <= 0.0F || edge_rect.height <= 0.0F || color.a == 0U) {
        return;
    }
    if (bstyle != GRAVITY_BORDER_DASHED && bstyle != GRAVITY_BORDER_DOTTED &&
        bstyle != GRAVITY_BORDER_DOUBLE) {
        fill_rect_aa(surf, edge_rect, GravityCssCornerRadii{}, color, scissor, use_simd, clip_mask);
        return;
    }
    const float thick = horizontal ? edge_rect.height : edge_rect.width;
    const float span = horizontal ? edge_rect.width : edge_rect.height;
    if (bstyle == GRAVITY_BORDER_DOUBLE) {
        const float stripe = std::max(1.0F, thick * kDoubleThird);
        if (horizontal) {
            fill_rect_aa(surf, GravityRect{edge_rect.x, edge_rect.y, edge_rect.width, stripe},
                         {}, color, scissor, use_simd, clip_mask);
            fill_rect_aa(surf,
                         GravityRect{edge_rect.x, edge_rect.y + edge_rect.height - stripe,
                                     edge_rect.width, stripe},
                         {}, color, scissor, use_simd, clip_mask);
        } else {
            fill_rect_aa(surf, GravityRect{edge_rect.x, edge_rect.y, stripe, edge_rect.height},
                         {}, color, scissor, use_simd, clip_mask);
            fill_rect_aa(surf,
                         GravityRect{edge_rect.x + edge_rect.width - stripe, edge_rect.y, stripe,
                                     edge_rect.height},
                         {}, color, scissor, use_simd, clip_mask);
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
        fill_rect_aa(surf, seg, GravityCssCornerRadii{}, color, scissor, use_simd, clip_mask);
    }
}

void stroke_border_aa(const PixelSurface& surf,
                      const GravityPaintCommand& cmd,
                      const GravityRect& scissor,
                      bool use_simd,
                      const ClipMaskView* clip_mask = nullptr) noexcept {
    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
    if (!has_radius) {
        const GravityRect top_r{cmd.rect.x, cmd.rect.y, cmd.rect.width, cmd.border_widths.top};
        const GravityRect right_r{cmd.rect.x + cmd.rect.width - cmd.border_widths.right,
                                  cmd.rect.y, cmd.border_widths.right, cmd.rect.height};
        const GravityRect bot_r{
            cmd.rect.x, cmd.rect.y + cmd.rect.height - cmd.border_widths.bottom,
            cmd.rect.width, cmd.border_widths.bottom};
        const GravityRect left_r{cmd.rect.x, cmd.rect.y, cmd.border_widths.left, cmd.rect.height};
        stroke_styled_edge(surf, top_r, cmd.border_styles[0], cmd.border_colors[0], true, scissor, use_simd, clip_mask);
        stroke_styled_edge(surf, right_r, cmd.border_styles[1], cmd.border_colors[1], false, scissor, use_simd, clip_mask);
        stroke_styled_edge(surf, bot_r, cmd.border_styles[2], cmd.border_colors[2], true, scissor, use_simd, clip_mask);
        stroke_styled_edge(surf, left_r, cmd.border_styles[3], cmd.border_colors[3], false, scissor, use_simd, clip_mask);
        return;
    }

    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, cmd.rect, scissor, ix0, iy0, ix1, iy1)) return;

    const GravityRect in_rect{
        cmd.rect.x + cmd.border_widths.left,
        cmd.rect.y + cmd.border_widths.top,
        std::max(0.0F, cmd.rect.width - cmd.border_widths.left - cmd.border_widths.right),
        std::max(0.0F, cmd.rect.height - cmd.border_widths.top - cmd.border_widths.bottom)};
    const GravityCssCornerRadii in_radii{
        std::max(0.0F, cmd.radii.top_left - std::max(cmd.border_widths.left, cmd.border_widths.top)),
        std::max(0.0F, cmd.radii.top_right - std::max(cmd.border_widths.right, cmd.border_widths.top)),
        std::max(0.0F, cmd.radii.bottom_right - std::max(cmd.border_widths.right, cmd.border_widths.bottom)),
        std::max(0.0F, cmd.radii.bottom_left - std::max(cmd.border_widths.left, cmd.border_widths.bottom))};

    const float hw = cmd.rect.width * kHalf;
    const float hh = cmd.rect.height * kHalf;
    const float cx = cmd.rect.x + hw;
    const float cy = cmd.rect.y + hh;
    const float in_hw = in_rect.width * kHalf;
    const float in_hh = in_rect.height * kHalf;
    const float in_cx = in_rect.x + in_hw;
    const float in_cy = in_rect.y + in_hh;

    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    compute_opaque_interior_box(in_rect, in_radii, true, ix0, iy0, ix1, iy1, in_x0, in_y0, in_x1, in_y1);

    const float bwidths[4]{cmd.border_widths.top, cmd.border_widths.right,
                           cmd.border_widths.bottom, cmd.border_widths.left};

    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kHalf;
        const bool skip_mid = (py >= in_y0 && py < in_y1 && in_x0 < in_x1);
        for (int px = ix0; px < ix1; ++px) {
            if (skip_mid && px >= in_x0 && px < in_x1) {
                px = in_x1 - 1;
                continue;
            }
            const float fcx = static_cast<float>(px) + kHalf;
            const float out_cov = std::clamp(
                kAaWidth - sd_rounded_box(fcx - cx, fcy - cy, hw, hh, cmd.radii), 0.0F, 1.0F);
            if (out_cov <= kAlphaEps) continue;
            const float in_cov =
                (in_hw > 0.0F && in_hh > 0.0F)
                    ? std::clamp(kAaWidth - sd_rounded_box(fcx - in_cx, fcy - in_cy, in_hw, in_hh, in_radii),
                                 0.0F, 1.0F)
                    : 0.0F;
            const float ring_cov = std::max(0.0F, out_cov - in_cov) * eval_clip_mask(fcx, fcy, clip_mask);
            if (ring_cov <= kAlphaEps) continue;

            const float ndx = (fcx - cx) / std::max(1.0F, hw);
            const float ndy = (fcy - cy) / std::max(1.0F, hh);
            size_t side = 0U;
            if (std::fabs(ndy) >= std::fabs(ndx)) {
                side = (ndy < 0.0F) ? 0U : 2U;
            } else {
                side = (ndx > 0.0F) ? 1U : 3U;
            }
            if (cmd.border_styles[side] == GRAVITY_BORDER_NONE || bwidths[side] <= 0.0F ||
                cmd.border_colors[side].a == 0U) {
                continue;
            }
            gravity::paint_internal::blend_pixel_scalar(
                surface_pixel_ptr(surf, px, py), cmd.border_colors[side], ring_cov);
        }
    }
}

void draw_image_bilinear(const PixelSurface& surf,
                         const GravityPaintCommand& cmd,
                         const GravityRect& scissor,
                         const ClipMaskView* clip_mask = nullptr) noexcept {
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
            const float clip_cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius) *
                                   eval_clip_mask(fcx, fcy, clip_mask);
            if (clip_cov <= kAlphaEps) continue;

            /* Exact pixel-center mapping (D3D/OpenGL/Skia): maps (rect.x + 0.5) -> texel 0.0. */
            const float u = std::clamp(
                ((fcx - cmd.rect.x) / cmd.rect.width) * static_cast<float>(cmd.image_width) - kHalf,
                0.0F, static_cast<float>(cmd.image_width - 1U));
            const float v = std::clamp(
                ((fcy - cmd.rect.y) / cmd.rect.height) * static_cast<float>(cmd.image_height) - kHalf,
                0.0F, static_cast<float>(cmd.image_height - 1U));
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
            if (fx <= kAlphaEps && fy <= kAlphaEps) {
                const GravityCssColor exact{p00[0], p00[1], p00[2], p00[3]};
                gravity::paint_internal::blend_pixel_scalar(
                    surface_pixel_ptr(surf, px, py), exact, clip_cov);
                continue;
            }
            const uint8_t* p10 = sample(sx1, sy0);
            const uint8_t* p01 = sample(sx0, sy1);
            const uint8_t* p11 = sample(sx1, sy1);

            const float w00 = (1.0F - fx) * (1.0F - fy);
            const float w10 = fx * (1.0F - fy);
            const float w01 = (1.0F - fx) * fy;
            const float w11 = fx * fy;

            /* Premultiplied-alpha bilinear interpolation prevents dark fringes near transparent texels. */
            const float a00 = static_cast<float>(p00[3]) * w00;
            const float a10 = static_cast<float>(p10[3]) * w10;
            const float a01 = static_cast<float>(p01[3]) * w01;
            const float a11 = static_cast<float>(p11[3]) * w11;
            const float out_a = a00 + a10 + a01 + a11;

            GravityCssColor src{};
            if (out_a > kAlphaEps) {
                const float inv_a = 1.0F / out_a;
                const long max_ch = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
                src.r = static_cast<uint8_t>(std::clamp(std::lround((p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11) * inv_a), 0L, max_ch));
                src.g = static_cast<uint8_t>(std::clamp(std::lround((p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11) * inv_a), 0L, max_ch));
                src.b = static_cast<uint8_t>(std::clamp(std::lround((p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11) * inv_a), 0L, max_ch));
                src.a = static_cast<uint8_t>(std::clamp(std::lround(out_a), 0L, max_ch));
            }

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
    if (cmd.text.data == nullptr || cmd.text.length == 0U || cmd.color.a == 0U ||
        cmd.font_size_px <= 0.0F) {
        return run;
    }
    const float fs = cmd.font_size_px;
    const float char_adv =
        fs * static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    const float glyph_h = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                          static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    float cursor_x = cmd.vertical_text
                         ? (cmd.rect.x + std::max(0.0F, (cmd.rect.width - fs) * kHalf))
                         : cmd.rect.x;
    float cursor_y = cmd.rect.y;
    const float top_y = cmd.rect.y + std::max(0.0F, (cmd.rect.height - glyph_h) * kHalf);
    const bool has_glyph_port = (opts != nullptr && opts->glyph_port.rasterize_codepoint != nullptr);
    const float baseline_y =
        has_glyph_port ? (cmd.rect.y + (cmd.rect.height - fs) * kHalf + glyph_h)
                       : (top_y + glyph_h);

    if (!cmd.vertical_text && opts != nullptr &&
        (opts->glyph_port.rasterize_shaped_run_family != nullptr ||
         opts->glyph_port.rasterize_shaped_run != nullptr)) {
        const GravityShapedGlyph* shaped = nullptr;
        size_t shaped_count = 0U;
        void* run_tok = nullptr;
        const bool shaped_ok =
            (opts->glyph_port.rasterize_shaped_run_family != nullptr)
                ? opts->glyph_port.rasterize_shaped_run_family(
                      cmd.text.data, cmd.text.length, fs, cmd.font_weight, cmd.direction,
                      cmd.font_family.data, cmd.font_family.length, cmd.font_italic,
                      &shaped, &shaped_count, &run_tok, opts->glyph_port.user_ctx)
                : opts->glyph_port.rasterize_shaped_run(
                      cmd.text.data, cmd.text.length, fs, cmd.font_weight, cmd.direction,
                      &shaped, &shaped_count, &run_tok, opts->glyph_port.user_ctx);
        if (shaped_ok) {
            float last_base_x = cursor_x;
            for (size_t gi = 0U; gi < shaped_count; ++gi) {
                const GravityShapedGlyph& sg = shaped[gi];
                const float draw_x = (sg.is_mark && gi > 0U) ? last_base_x : cursor_x;
                if (sg.alpha_coverage != nullptr && sg.width > 0U && sg.height > 0U) {
                    PreparedGlyphQuad q{};
                    q.gx = std::round(draw_x) + static_cast<float>(sg.bearing_x);
                    q.gy = std::round(baseline_y) - static_cast<float>(sg.bearing_y);
                    q.w = sg.width;
                    q.h = sg.height;
                    const size_t byte_cnt =
                        static_cast<size_t>(sg.width) * static_cast<size_t>(sg.height);
                    q.alpha_offset = alpha_pool.size();
                    alpha_pool.insert(alpha_pool.end(), sg.alpha_coverage,
                                      sg.alpha_coverage + byte_cnt);
                    run.quads.push_back(q);
                    run.bounds = union_rect(
                        run.bounds,
                        GravityRect{q.gx, q.gy, static_cast<float>(q.w), static_cast<float>(q.h)});
                }
                if (!sg.is_mark) {
                    last_base_x = cursor_x;
                }
                const float adv = (sg.is_mark && gi > 0U) ? 0.0F
                                  : (sg.advance_px > 0.0F ? sg.advance_px : char_adv);
                cursor_x += adv;
            }
            if (opts->glyph_port.free_shaped_run != nullptr) {
                opts->glyph_port.free_shaped_run(run_tok, opts->glyph_port.user_ctx);
            }
            return run;
        }
    }

    size_t i = 0U;
    while (i < cmd.text.length) {
        const uint32_t cp = next_utf8_cp(cmd.text.data, cmd.text.length, i);
        if ((cp >= static_cast<uint32_t>(GRAVITY_UNICODE_ZWSP) &&
             cp <= static_cast<uint32_t>(GRAVITY_UNICODE_RLM)) ||
            (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRE) &&
             cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_RLO)) ||
            cp == static_cast<uint32_t>(GRAVITY_UNICODE_WORD_JOINER) ||
            (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRI) &&
             cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_PDI)) ||
            cp == static_cast<uint32_t>(GRAVITY_UNICODE_BOM)) {
            continue;
        }
        if (has_glyph_port) {
            GravityGlyphBitmap bmp{};
            void* gtok = nullptr;
            const bool glyph_ok =
                (opts->glyph_port.rasterize_codepoint_family != nullptr)
                    ? opts->glyph_port.rasterize_codepoint_family(
                          cp, fs, cmd.font_weight, cmd.font_family.data, cmd.font_family.length,
                          cmd.font_italic, &bmp, &gtok, opts->glyph_port.user_ctx)
                    : opts->glyph_port.rasterize_codepoint(
                          cp, fs, cmd.font_weight, &bmp, &gtok, opts->glyph_port.user_ctx);
            if (glyph_ok) {
                if (bmp.alpha_coverage != nullptr && bmp.width > 0U && bmp.height > 0U) {
                    PreparedGlyphQuad q{};
                    q.gx = cmd.vertical_text
                               ? std::round(cmd.rect.x +
                                            std::max(0.0F,
                                                     (cmd.rect.width - static_cast<float>(bmp.width)) * kHalf))
                               : (std::round(cursor_x) + static_cast<float>(bmp.bearing_x));
                    q.gy = cmd.vertical_text
                               ? std::round(cursor_y)
                               : (std::round(baseline_y) - static_cast<float>(bmp.bearing_y));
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
                const float adv = bmp.advance_px > 0.0F ? bmp.advance_px : char_adv;
                const bool glyph_upright =
                    cmd.vertical_upright || (cp >= 0x2E80U && cp <= 0xFAFFU);
                if (cmd.vertical_text) cursor_y += glyph_upright ? (fs > 0.0F ? fs : adv) : adv;
                else cursor_x += adv;
                continue;
            }
        }

        if (cp == ' ') {
            if (cmd.vertical_text) cursor_y += (cmd.vertical_upright && fs > 0.0F) ? fs : char_adv;
            else cursor_x += char_adv;
            continue;
        }
        const bool dot_upright = cmd.vertical_upright || (cp >= 0x2E80U && cp <= 0xFAFFU);
        const float px_w = std::max(1.0F, (char_adv * kSpaceWidthScale) / kBitmapCols);
        const float eff_glyph_h =
            (cmd.vertical_text && !dot_upright) ? std::min(glyph_h, char_adv * kSpaceWidthScale) : glyph_h;
        const float px_h = std::max(1.0F, eff_glyph_h / kBitmapRows);
        const float qx = std::round(cursor_x);
        const float qy = std::round(cmd.vertical_text ? cursor_y : top_y);
        PreparedGlyphQuad q{};
        q.is_bitmap_dot_glyph = true;
        q.codepoint = cp;
        q.gx = qx;
        q.gy = qy;
        q.px_w = px_w;
        q.px_h = px_h;
        run.quads.push_back(q);
        run.bounds = union_rect(
            run.bounds,
            GravityRect{qx, qy, kBitmapCols * px_w, kBitmapRows * px_h});
        if (cmd.vertical_text) cursor_y += dot_upright ? (fs > 0.0F ? fs : char_adv) : char_adv;
        else cursor_x += char_adv;
    }
    return run;
}

void draw_prepared_text_run(const PixelSurface& surf,
                            const GravityPaintCommand& cmd,
                            const PreparedTextRun& run,
                            const std::vector<uint8_t>& alpha_pool,
                            const GravityRect& scissor,
                            bool use_simd,
                            const ClipMaskView* clip_mask = nullptr,
                            float offset_x = 0.0F,
                            float offset_y = 0.0F) noexcept {
    if (run.quads.empty() || cmd.color.a == 0U) return;
    const float sx0 = static_cast<float>(surf.origin_x);
    const float sy0 = static_cast<float>(surf.origin_y);
    const float sx1 = static_cast<float>(surf.origin_x + static_cast<int32_t>(surf.width));
    const float sy1 = static_cast<float>(surf.origin_y + static_cast<int32_t>(surf.height));
    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);

    for (const PreparedGlyphQuad& q : run.quads) {
        const float qx = q.gx + offset_x;
        const float qy = q.gy + offset_y;
        if (!q.is_bitmap_dot_glyph) {
            const int ix0 = static_cast<int>(std::max({sx0, scissor.x, qx}));
            const int iy0 = static_cast<int>(std::max({sy0, scissor.y, qy}));
            const int ix1 =
                static_cast<int>(std::min({sx1, scissor.x + scissor.width, qx + static_cast<float>(q.w)}));
            const int iy1 =
                static_cast<int>(std::min({sy1, scissor.y + scissor.height, qy + static_cast<float>(q.h)}));
            if (ix0 >= ix1 || iy0 >= iy1) continue;
            const int gx_i = static_cast<int>(qx);
            const int gy_i = static_cast<int>(qy);
            const size_t row_w = static_cast<size_t>(ix1 - ix0);
            for (int py = iy0; py < iy1; ++py) {
                const uint32_t by = static_cast<uint32_t>(py - gy_i);
                const uint32_t bx0 = static_cast<uint32_t>(ix0 - gx_i);
                const uint8_t* cov_ptr =
                    alpha_pool.data() + q.alpha_offset + static_cast<size_t>(by) * q.w + bx0;
                if (!has_clip_mask) {
                    dispatch_blend_alpha_mask_span(
                        surface_pixel_ptr(surf, ix0, py), cov_ptr, row_w, cmd.color, use_simd);
                } else {
                    const float fcy = static_cast<float>(py) + kHalf;
                    for (int px = ix0; px < ix1; ++px) {
                        const float cov = (static_cast<float>(cov_ptr[px - ix0]) / max_c) *
                                          eval_clip_mask(static_cast<float>(px) + kHalf, fcy, clip_mask);
                        if (cov > kAlphaEps) {
                            gravity::paint_internal::blend_pixel_scalar(
                                surface_pixel_ptr(surf, px, py), cmd.color, cov);
                        }
                    }
                }
            }
        } else {
            const uint32_t cp = q.codepoint;
            const bool invisible_cp =
                (cp == static_cast<uint32_t>(GRAVITY_UNICODE_SPACE) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_TAB) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_LF) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_FF) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_CR) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_NBSP) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_ZWSP) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_ZWNJ) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_ZWJ) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_LRM) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_RLM) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_WORD_JOINER) ||
                 cp == static_cast<uint32_t>(GRAVITY_UNICODE_BOM) ||
                 (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRE) &&
                  cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_RLO)) ||
                 (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRI) &&
                  cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_PDI)));
            if (invisible_cp) continue;
            const GravityRect glyph_rect{qx, qy, kBitmapCols * q.px_w, kBitmapRows * q.px_h};
            const GravityRect hit = intersect_rect(glyph_rect, scissor);
            if (hit.width <= 0.0F || hit.height <= 0.0F) continue;
            const auto rows = glyph_rows_for_char(static_cast<uint8_t>(
                cp <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_ASCII) ? cp : GRAVITY_UNICODE_QUESTION));
            for (int r = 0; r < 7; ++r) {
                for (int c = 0; c < 5; ++c) {
                    if ((rows[static_cast<size_t>(r)] & (1U << (4 - c))) != 0U) {
                        const GravityRect dot{qx + static_cast<float>(c) * q.px_w,
                                              qy + static_cast<float>(r) * q.px_h,
                                              q.px_w, q.px_h};
                        fill_rect_aa(surf, dot, GravityCssCornerRadii{}, cmd.color, scissor, use_simd, clip_mask);
                    }
                }
            }
        }
    }
}

void draw_text_shadow_aa(const PixelSurface& surf,
                         const GravityPaintCommand& cmd,
                         const PreparedTextRun& run,
                         const std::vector<uint8_t>& alpha_pool,
                         const GravityRect& scissor,
                         bool use_simd,
                         const ClipMaskView* clip_mask) noexcept {
    if (run.quads.empty() || cmd.text_shadow.color.a == 0U) return;
    if (cmd.text_shadow.blur_px <= kHalf) {
        draw_prepared_text_run(surf, cmd, run, alpha_pool, scissor, use_simd, clip_mask,
                               cmd.text_shadow.offset_x_px, cmd.text_shadow.offset_y_px);
        return;
    }
    const float blur_r = std::min(cmd.text_shadow.blur_px * kBlurSigmaRadiusMult,
                                  static_cast<float>(kBlurMaxRadiusPx));
    const GravityRect raw_bounds{
        run.bounds.x + cmd.text_shadow.offset_x_px - blur_r,
        run.bounds.y + cmd.text_shadow.offset_y_px - blur_r,
        run.bounds.width + 2.0F * blur_r,
        run.bounds.height + 2.0F * blur_r};
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(surf, raw_bounds, scissor, ix0, iy0, ix1, iy1)) return;

    const int rw = ix1 - ix0;
    const int rh = iy1 - iy0;
    std::vector<uint8_t> tmp(static_cast<size_t>(rw) * static_cast<size_t>(rh) * kRgbaBytesPerPixel, 0U);
    const PixelSurface tmp_surf{tmp.data(), ix0, iy0, static_cast<uint32_t>(rw), static_cast<uint32_t>(rh),
                                static_cast<uint32_t>(rw)};
    GravityPaintCommand mask_cmd = cmd;
    mask_cmd.color = GravityCssColor{
        static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX),
        static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX),
        static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX),
        cmd.text_shadow.color.a};
    draw_prepared_text_run(tmp_surf, mask_cmd, run, alpha_pool,
                           GravityRect{static_cast<float>(ix0), static_cast<float>(iy0),
                                       static_cast<float>(rw), static_cast<float>(rh)},
                           use_simd, nullptr, cmd.text_shadow.offset_x_px, cmd.text_shadow.offset_y_px);

    /* CSS Backgrounds 3 §7.1.1 / Text Decoration 3 §4: Gaussian sigma is half the blur radius. */
    const float sigma = std::max(kHalf, cmd.text_shadow.blur_px * kHalf);
    const int rad = std::clamp(static_cast<int>(std::ceil(sigma * kBlurSigmaRadiusMult)), 1, kBlurMaxRadiusPx);
    std::vector<float> kern(static_cast<size_t>(rad * 2 + 1));
    float ksum = 0.0F;
    for (int k = -rad; k <= rad; ++k) {
        const float w = std::exp(-kHalf * static_cast<float>(k * k) / (sigma * sigma));
        kern[static_cast<size_t>(k + rad)] = w;
        ksum += w;
    }
    for (float& w : kern) w /= ksum;

    std::vector<float> pass1(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0.0F);
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            float acc = 0.0F;
            for (int k = -rad; k <= rad; ++k) {
                const int sx = std::clamp(x + k, 0, rw - 1);
                acc += (static_cast<float>(tmp[(static_cast<size_t>(y) * rw + sx) * kRgbaBytesPerPixel + 3U]) / max_c) *
                       kern[static_cast<size_t>(k + rad)];
            }
            pass1[static_cast<size_t>(y) * rw + x] = acc;
        }
    }
    for (int y = 0; y < rh; ++y) {
        const float fcy = static_cast<float>(iy0 + y) + kHalf;
        for (int x = 0; x < rw; ++x) {
            float acc = 0.0F;
            for (int k = -rad; k <= rad; ++k) {
                const int sy = std::clamp(y + k, 0, rh - 1);
                acc += pass1[static_cast<size_t>(sy) * rw + x] * kern[static_cast<size_t>(k + rad)];
            }
            const float cov = acc * eval_clip_mask(static_cast<float>(ix0 + x) + kHalf, fcy, clip_mask);
            if (cov > kAlphaEps) {
                gravity::paint_internal::blend_pixel_scalar(
                    surface_pixel_ptr(surf, ix0 + x, iy0 + y), cmd.text_shadow.color, cov);
            }
        }
    }
}

void draw_text_decoration_aa(const PixelSurface& surf,
                             const GravityPaintCommand& cmd,
                             const GravityRect& scissor,
                             bool use_simd,
                             const ClipMaskView* clip_mask) noexcept {
    if (cmd.text_decoration_line == 0U || cmd.color.a == 0U || cmd.rect.width <= 0.0F) return;
    const float fs = cmd.font_size_px > 0.0F ? cmd.font_size_px
                                             : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const float glyph_h = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                          static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    const float top_y = cmd.rect.y + std::max(0.0F, (cmd.rect.height - glyph_h) * kHalf);
    const float thick = std::max(kTextDecMinThickPx, std::floor(fs / kTextDecScaleDen + kHalf));
    if ((cmd.text_decoration_line & GRAVITY_TEXT_DEC_UNDERLINE) != 0U) {
        const float uy = top_y + glyph_h + std::max(kTextDecMinThickPx, fs * kTextDecUnderlineGapFrac);
        fill_rect_aa(surf, GravityRect{cmd.rect.x, uy, cmd.rect.width, thick},
                     {}, cmd.color, scissor, use_simd, clip_mask);
    }
    if ((cmd.text_decoration_line & GRAVITY_TEXT_DEC_OVERLINE) != 0U) {
        fill_rect_aa(surf, GravityRect{cmd.rect.x, top_y, cmd.rect.width, thick},
                     {}, cmd.color, scissor, use_simd, clip_mask);
    }
    if ((cmd.text_decoration_line & GRAVITY_TEXT_DEC_LINE_THROUGH) != 0U) {
        const float ly = top_y + glyph_h * kTextDecLineThroughFrac;
        fill_rect_aa(surf, GravityRect{cmd.rect.x, ly, cmd.rect.width, thick},
                     {}, cmd.color, scissor, use_simd, clip_mask);
    }
}

float eval_blend_channel(float b, float s, GravityCssBlendMode mode) noexcept {
    auto hard_light = [](float bg, float fg) noexcept -> float {
        return (fg <= kHalf) ? (2.0F * bg * fg) : (1.0F - 2.0F * (1.0F - bg) * (1.0F - fg));
    };
    switch (mode) {
        case GRAVITY_BLEND_MULTIPLY: return b * s;
        case GRAVITY_BLEND_SCREEN: return b + s - b * s;
        case GRAVITY_BLEND_OVERLAY: return hard_light(s, b);
        case GRAVITY_BLEND_DARKEN: return std::min(b, s);
        case GRAVITY_BLEND_LIGHTEN: return std::max(b, s);
        case GRAVITY_BLEND_COLOR_DODGE:
            return (b <= kAlphaEps) ? 0.0F : (s >= 1.0F - kAlphaEps) ? 1.0F : std::min(1.0F, b / (1.0F - s));
        case GRAVITY_BLEND_COLOR_BURN:
            return (b >= 1.0F - kAlphaEps) ? 1.0F : (s <= kAlphaEps) ? 0.0F : 1.0F - std::min(1.0F, (1.0F - b) / s);
        case GRAVITY_BLEND_HARD_LIGHT: return hard_light(b, s);
        case GRAVITY_BLEND_SOFT_LIGHT: {
            const float d = (b <= kSoftLightLowThresh)
                                ? ((kSoftLightCoeffA * b - kSoftLightCoeffB) * b + kSoftLightCoeffC) * b
                                : std::sqrt(std::max(0.0F, b));
            return (s <= kHalf) ? (b - (1.0F - 2.0F * s) * b * (1.0F - b))
                                : (b + (2.0F * s - 1.0F) * (d - b));
        }
        case GRAVITY_BLEND_DIFFERENCE: return std::fabs(b - s);
        case GRAVITY_BLEND_EXCLUSION: return b + s - 2.0F * b * s;
        case GRAVITY_BLEND_NORMAL:
        default: return s;
    }
}

void composite_opacity_surface(const PixelSurface& dst,
                               const PixelSurface& src,
                               const GravityRect& clip,
                               float opacity,
                               bool use_simd,
                               GravityCssBlendMode blend_mode = GRAVITY_BLEND_NORMAL) noexcept {
    if (opacity <= 0.0F) return;
    const GravityRect src_rect{
        static_cast<float>(src.origin_x), static_cast<float>(src.origin_y),
        static_cast<float>(src.width), static_cast<float>(src.height)};
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(dst, src_rect, clip, ix0, iy0, ix1, iy1)) return;
    if (blend_mode == GRAVITY_BLEND_NORMAL) {
        const size_t row_w = static_cast<size_t>(ix1 - ix0);
        for (int py = iy0; py < iy1; ++py) {
            dispatch_blend_rgba_span(surface_pixel_ptr(dst, ix0, py),
                                     surface_pixel_ptr(src, ix0, py),
                                     row_w, opacity, use_simd);
        }
        return;
    }
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float op = std::clamp(opacity, 0.0F, 1.0F);
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const uint8_t* sp = surface_pixel_ptr(src, px, py);
            const float a_s = (static_cast<float>(sp[3]) / max_c) * op;
            if (a_s <= kAlphaEps) continue;
            uint8_t* dp = surface_pixel_ptr(dst, px, py);
            const float a_b = static_cast<float>(dp[3]) / max_c;
            const float a_o = a_s + a_b * (1.0F - a_s);
            if (a_o <= kAlphaEps) continue;
            for (int c = 0; c < 3; ++c) {
                const float cs = static_cast<float>(sp[c]) / max_c;
                const float cb = static_cast<float>(dp[c]) / max_c;
                const float f = (1.0F - a_b) * cs + a_b * eval_blend_channel(cb, cs, blend_mode);
                const float co = (a_s * f + (1.0F - a_s) * a_b * cb) / a_o;
                dp[c] = static_cast<uint8_t>(std::clamp(std::lround(co * max_c),
                                                        0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            }
            dp[3] = static_cast<uint8_t>(std::clamp(std::lround(a_o * max_c),
                                                    0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
        }
    }
}

void apply_gaussian_blur_surface(const PixelSurface& surf, float sigma_px) noexcept {
    if (sigma_px <= kHalf || surf.width == 0U || surf.height == 0U) return;
    const int rad = std::clamp(static_cast<int>(std::ceil(sigma_px * kBlurSigmaRadiusMult)),
                               1, kBlurMaxRadiusPx);
    std::vector<float> kern(static_cast<size_t>(rad * 2 + 1));
    float ksum = 0.0F;
    for (int k = -rad; k <= rad; ++k) {
        const float w = std::exp(-kHalf * static_cast<float>(k * k) / (sigma_px * sigma_px));
        kern[static_cast<size_t>(k + rad)] = w;
        ksum += w;
    }
    for (float& w : kern) w /= ksum;

    const uint32_t w = surf.width;
    const uint32_t h = surf.height;
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    std::vector<float> tmp(static_cast<size_t>(w) * h * kRgbaBytesPerPixel, 0.0F);
    for (uint32_t y = 0U; y < h; ++y) {
        const uint8_t* row = surf.rgba + static_cast<size_t>(y) * surf.stride_px * kRgbaBytesPerPixel;
        for (uint32_t x = 0U; x < w; ++x) {
            float pr = 0.0F, pg = 0.0F, pb = 0.0F, pa = 0.0F;
            for (int k = -rad; k <= rad; ++k) {
                const uint32_t sx = static_cast<uint32_t>(std::clamp(static_cast<int>(x) + k, 0, static_cast<int>(w) - 1));
                const uint8_t* sp = row + static_cast<size_t>(sx) * kRgbaBytesPerPixel;
                const float sa = static_cast<float>(sp[3]) / max_c;
                const float kw = kern[static_cast<size_t>(k + rad)];
                pr += (static_cast<float>(sp[0]) / max_c) * sa * kw;
                pg += (static_cast<float>(sp[1]) / max_c) * sa * kw;
                pb += (static_cast<float>(sp[2]) / max_c) * sa * kw;
                pa += sa * kw;
            }
            const size_t oi = (static_cast<size_t>(y) * w + x) * kRgbaBytesPerPixel;
            tmp[oi + 0U] = pr; tmp[oi + 1U] = pg; tmp[oi + 2U] = pb; tmp[oi + 3U] = pa;
        }
    }
    for (uint32_t y = 0U; y < h; ++y) {
        uint8_t* row = surf.rgba + static_cast<size_t>(y) * surf.stride_px * kRgbaBytesPerPixel;
        for (uint32_t x = 0U; x < w; ++x) {
            float pr = 0.0F, pg = 0.0F, pb = 0.0F, pa = 0.0F;
            for (int k = -rad; k <= rad; ++k) {
                const uint32_t sy = static_cast<uint32_t>(std::clamp(static_cast<int>(y) + k, 0, static_cast<int>(h) - 1));
                const size_t ii = (static_cast<size_t>(sy) * w + x) * kRgbaBytesPerPixel;
                const float kw = kern[static_cast<size_t>(k + rad)];
                pr += tmp[ii + 0U] * kw;
                pg += tmp[ii + 1U] * kw;
                pb += tmp[ii + 2U] * kw;
                pa += tmp[ii + 3U] * kw;
            }
            uint8_t* dp = row + static_cast<size_t>(x) * kRgbaBytesPerPixel;
            if (pa <= kAlphaEps) {
                dp[0] = dp[1] = dp[2] = dp[3] = 0U;
            } else {
                const float inv_a = max_c / pa;
                dp[0] = static_cast<uint8_t>(std::clamp(std::lround(pr * inv_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                dp[1] = static_cast<uint8_t>(std::clamp(std::lround(pg * inv_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                dp[2] = static_cast<uint8_t>(std::clamp(std::lround(pb * inv_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                dp[3] = static_cast<uint8_t>(std::clamp(std::lround(pa * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            }
        }
    }
}

void apply_layer_fx_surface(const PixelSurface& surf, const GravityPaintCommand& fx_cmd) noexcept {
    const GravityCssFilter& f = fx_cmd.filter;
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);

    if (f.grayscale > 0.0F || std::fabs(f.brightness - 1.0F) > kAlphaEps ||
        std::fabs(f.contrast - 1.0F) > kAlphaEps || std::fabs(f.opacity - 1.0F) > kAlphaEps) {
        const float gs = std::clamp(f.grayscale, 0.0F, 1.0F);
        const float br = std::max(0.0F, f.brightness);
        const float ct = std::max(0.0F, f.contrast);
        const float op = std::clamp(f.opacity, 0.0F, 1.0F);
        for (uint32_t y = 0U; y < surf.height; ++y) {
            uint8_t* row = surf.rgba + static_cast<size_t>(y) * surf.stride_px * kRgbaBytesPerPixel;
            for (uint32_t x = 0U; x < surf.width; ++x) {
                uint8_t* p = row + static_cast<size_t>(x) * kRgbaBytesPerPixel;
                if (p[3] == 0U) continue;
                float r = static_cast<float>(p[0]) / max_c;
                float g = static_cast<float>(p[1]) / max_c;
                float b = static_cast<float>(p[2]) / max_c;
                if (gs > 0.0F) {
                    const float luma = kLumaR * r + kLumaG * g + kLumaB * b;
                    r += (luma - r) * gs;
                    g += (luma - g) * gs;
                    b += (luma - b) * gs;
                }
                if (std::fabs(br - 1.0F) > kAlphaEps) {
                    r *= br; g *= br; b *= br;
                }
                if (std::fabs(ct - 1.0F) > kAlphaEps) {
                    r = (r - kHalf) * ct + kHalf;
                    g = (g - kHalf) * ct + kHalf;
                    b = (b - kHalf) * ct + kHalf;
                }
                p[0] = static_cast<uint8_t>(std::clamp(std::lround(r * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                p[1] = static_cast<uint8_t>(std::clamp(std::lround(g * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                p[2] = static_cast<uint8_t>(std::clamp(std::lround(b * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                if (std::fabs(op - 1.0F) > kAlphaEps) {
                    p[3] = static_cast<uint8_t>(std::clamp(std::lround(p[3] * op), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                }
            }
        }
    }

    if (f.blur_px > kHalf) {
        apply_gaussian_blur_surface(surf, f.blur_px);
    }

    if (f.has_drop_shadow && f.drop_shadow.has_shadow && f.drop_shadow.color.a > 0U) {
        std::vector<uint8_t> sh_rgba(
            static_cast<size_t>(surf.width) * surf.height * kRgbaBytesPerPixel, 0U);
        const PixelSurface sh_surf{sh_rgba.data(), surf.origin_x, surf.origin_y, surf.width,
                                   surf.height, surf.width};
        const int ox = static_cast<int>(std::lround(f.drop_shadow.offset_x_px));
        const int oy = static_cast<int>(std::lround(f.drop_shadow.offset_y_px));
        for (uint32_t y = 0U; y < surf.height; ++y) {
            const int sy = static_cast<int>(y) - oy;
            if (sy < 0 || sy >= static_cast<int>(surf.height)) continue;
            for (uint32_t x = 0U; x < surf.width; ++x) {
                const int sx = static_cast<int>(x) - ox;
                if (sx < 0 || sx >= static_cast<int>(surf.width)) continue;
                const uint8_t src_a = surf.rgba[(static_cast<size_t>(sy) * surf.stride_px + sx) * kRgbaBytesPerPixel + 3U];
                if (src_a == 0U) continue;
                const size_t di = (static_cast<size_t>(y) * surf.width + x) * kRgbaBytesPerPixel;
                sh_rgba[di + 0U] = f.drop_shadow.color.r;
                sh_rgba[di + 1U] = f.drop_shadow.color.g;
                sh_rgba[di + 2U] = f.drop_shadow.color.b;
                sh_rgba[di + 3U] = static_cast<uint8_t>(
                    (static_cast<uint32_t>(src_a) * f.drop_shadow.color.a +
                     static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) / 2U) /
                    static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX));
            }
        }
        if (f.drop_shadow.blur_px > kHalf) {
            apply_gaussian_blur_surface(sh_surf, f.drop_shadow.blur_px);
        }
        for (uint32_t y = 0U; y < surf.height; ++y) {
            for (uint32_t x = 0U; x < surf.width; ++x) {
                const size_t di = (static_cast<size_t>(y) * surf.stride_px + x) * kRgbaBytesPerPixel;
                const size_t si = (static_cast<size_t>(y) * surf.width + x) * kRgbaBytesPerPixel;
                const GravityCssColor fg{surf.rgba[di], surf.rgba[di + 1U], surf.rgba[di + 2U], surf.rgba[di + 3U]};
                std::memcpy(surf.rgba + di, sh_rgba.data() + si, kRgbaBytesPerPixel);
                gravity::paint_internal::blend_pixel_scalar(surf.rgba + di, fg, 1.0F);
            }
        }
    }

    if (fx_cmd.has_mask && fx_cmd.mask_rgba != nullptr &&
        fx_cmd.mask_width > 0U && fx_cmd.mask_height > 0U &&
        fx_cmd.rect.width > 0.0F && fx_cmd.rect.height > 0.0F) {
        /* CSS Masking 1 §7: resolve mask-size, mask-position, and mask-repeat with bilinear sampling. */
        const float nat_w = static_cast<float>(fx_cmd.mask_width);
        const float nat_h = static_cast<float>(fx_cmd.mask_height);
        const float nat_ratio = nat_w / std::max(1.0F, nat_h);
        float draw_w = fx_cmd.rect.width;
        float draw_h = fx_cmd.rect.height;
        bool mask_empty = false;
        if (fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_CONTAIN ||
            fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_COVER) {
            const float sx = fx_cmd.rect.width / nat_w;
            const float sy = fx_cmd.rect.height / nat_h;
            const float s = (fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_CONTAIN)
                                ? std::min(sx, sy)
                                : std::max(sx, sy);
            draw_w = std::max(0.0F, nat_w * s);
            draw_h = std::max(0.0F, nat_h * s);
        } else if (fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_EXPLICIT) {
            auto eval_mdim = [](GravityCssLength len, float basis, bool& is_auto) noexcept -> float {
                if (len.unit == GRAVITY_LEN_PX) {
                    is_auto = false;
                    return std::max(0.0F, len.value);
                }
                if (len.unit == GRAVITY_LEN_PERCENT) {
                    is_auto = false;
                    return std::max(0.0F, (len.value / kPercentDivisor) * basis);
                }
                if (len.unit == GRAVITY_LEN_CALC) {
                    is_auto = false;
                    return std::max(0.0F, len.value + (len.percent / kPercentDivisor) * basis);
                }
                is_auto = true;
                return 0.0F;
            };
            bool w_auto = true;
            bool h_auto = true;
            const float rw = eval_mdim(fx_cmd.mask_size_w, fx_cmd.rect.width, w_auto);
            const float rh = eval_mdim(fx_cmd.mask_size_h, fx_cmd.rect.height, h_auto);
            if ((!w_auto && rw <= 0.0F) || (!h_auto && rh <= 0.0F)) {
                mask_empty = true;
            } else if (!w_auto && !h_auto) {
                draw_w = rw;
                draw_h = rh;
            } else if (!w_auto && h_auto) {
                draw_w = rw;
                draw_h = rw / nat_ratio;
            } else if (w_auto && !h_auto) {
                draw_h = rh;
                draw_w = rh * nat_ratio;
            }
        }
        const float ox = fx_cmd.mask_pos_x_is_px
                             ? fx_cmd.mask_pos_x_px
                             : (fx_cmd.mask_pos_x_pct / kPercentDivisor) * (fx_cmd.rect.width - draw_w);
        const float oy = fx_cmd.mask_pos_y_is_px
                             ? fx_cmd.mask_pos_y_px
                             : (fx_cmd.mask_pos_y_pct / kPercentDivisor) * (fx_cmd.rect.height - draw_h);
        const bool rep_x =
            (fx_cmd.mask_repeat == GRAVITY_BG_REPEAT || fx_cmd.mask_repeat == GRAVITY_BG_REPEAT_X);
        const bool rep_y =
            (fx_cmd.mask_repeat == GRAVITY_BG_REPEAT || fx_cmd.mask_repeat == GRAVITY_BG_REPEAT_Y);
        const float inv_w = (draw_w > kAlphaEps) ? (nat_w / draw_w) : 0.0F;
        const float inv_h = (draw_h > kAlphaEps) ? (nat_h / draw_h) : 0.0F;
        constexpr uint32_t kChanMax = static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX);
        auto sample_mask_a = [&](uint32_t mx, uint32_t my) noexcept -> float {
            return static_cast<float>(
                fx_cmd.mask_rgba[(static_cast<size_t>(my) * fx_cmd.mask_width + mx) *
                                     kRgbaBytesPerPixel + 3U]);
        };
        for (uint32_t y = 0U; y < surf.height; ++y) {
            const float fcy = static_cast<float>(surf.origin_y + static_cast<int32_t>(y)) + kHalf;
            const float ry = fcy - fx_cmd.rect.y;
            uint8_t* row = surf.rgba + static_cast<size_t>(y) * surf.stride_px * kRgbaBytesPerPixel;
            for (uint32_t x = 0U; x < surf.width; ++x) {
                uint8_t* p = row + static_cast<size_t>(x) * kRgbaBytesPerPixel;
                if (p[3] == 0U) continue;
                const float fcx = static_cast<float>(surf.origin_x + static_cast<int32_t>(x)) + kHalf;
                const float rx = fcx - fx_cmd.rect.x;
                if (mask_empty || draw_w <= kAlphaEps || draw_h <= kAlphaEps ||
                    rx < 0.0F || ry < 0.0F || rx >= fx_cmd.rect.width || ry >= fx_cmd.rect.height) {
                    p[3] = 0U;
                    continue;
                }
                float lx = rx - ox;
                float ly = ry - oy;
                if (rep_x) {
                    lx = std::fmod(lx, draw_w);
                    if (lx < 0.0F) lx += draw_w;
                } else if (lx < 0.0F || lx >= draw_w) {
                    p[3] = 0U;
                    continue;
                }
                if (rep_y) {
                    ly = std::fmod(ly, draw_h);
                    if (ly < 0.0F) ly += draw_h;
                } else if (ly < 0.0F || ly >= draw_h) {
                    p[3] = 0U;
                    continue;
                }
                const float u = std::clamp(lx * inv_w - kHalf, 0.0F, nat_w - 1.0F);
                const float v = std::clamp(ly * inv_h - kHalf, 0.0F, nat_h - 1.0F);
                const uint32_t mx0 = static_cast<uint32_t>(std::floor(u));
                const uint32_t my0 = static_cast<uint32_t>(std::floor(v));
                const uint32_t mx1 = std::min<uint32_t>(fx_cmd.mask_width - 1U, mx0 + 1U);
                const uint32_t my1 = std::min<uint32_t>(fx_cmd.mask_height - 1U, my0 + 1U);
                const float fx = u - static_cast<float>(mx0);
                const float fy = v - static_cast<float>(my0);
                const float ma_f =
                    sample_mask_a(mx0, my0) * (1.0F - fx) * (1.0F - fy) +
                    sample_mask_a(mx1, my0) * fx * (1.0F - fy) +
                    sample_mask_a(mx0, my1) * (1.0F - fx) * fy +
                    sample_mask_a(mx1, my1) * fx * fy;
                const uint32_t ma = static_cast<uint32_t>(std::clamp(std::lround(ma_f), 0L, static_cast<long>(kChanMax)));
                p[3] = static_cast<uint8_t>((static_cast<uint32_t>(p[3]) * ma + kChanMax / 2U) / kChanMax);
            }
        }
    } else if (fx_cmd.has_mask && fx_cmd.mask_gradient.has_gradient && fx_cmd.mask_gradient.stop_count >= 2U) {
        const GravityCssGradient resolved_mask = resolve_gradient_stops_for_tile(
            fx_cmd.mask_gradient, GRAVITY_GRADIENT_LINEAR, kHalf * kPercentDivisor,
            kHalf * kPercentDivisor, fx_cmd.rect);
        for (uint32_t y = 0U; y < surf.height; ++y) {
            const float fcy = static_cast<float>(surf.origin_y + static_cast<int32_t>(y)) + kHalf;
            uint8_t* row = surf.rgba + static_cast<size_t>(y) * surf.stride_px * kRgbaBytesPerPixel;
            for (uint32_t x = 0U; x < surf.width; ++x) {
                uint8_t* p = row + static_cast<size_t>(x) * kRgbaBytesPerPixel;
                if (p[3] == 0U) continue;
                const float fcx = static_cast<float>(surf.origin_x + static_cast<int32_t>(x)) + kHalf;
                const GravityCssColor mc = eval_gradient_at(
                    resolved_mask, GRAVITY_GRADIENT_LINEAR, false, kHalf * kPercentDivisor,
                    kHalf * kPercentDivisor, fx_cmd.rect, fcx, fcy);
                p[3] = static_cast<uint8_t>(
                    (static_cast<uint32_t>(p[3]) * mc.a +
                     static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) / 2U) /
                    static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX));
            }
        }
    }
}

struct PreparedCommand {
    GravityPaintCommand cmd{};
    GravityRect active_clip{};
    GravityRect bounds{};
    std::vector<uint32_t> clip_shape_indices;
    int32_t match_idx = -1;
    uint32_t text_idx = UINT32_MAX;
    bool subtree_has_offscreen = false;
};

struct PreparedScene {
    std::vector<PreparedCommand> cmds;
    std::vector<ClipShape> clip_shapes;
    std::vector<PreparedTextRun> text_runs;
    std::vector<uint8_t> glyph_alpha_pool;
};

GravityRect command_drawable_bounds(const GravityPaintCommand& cmd,
                                    const GravityRect& active_clip,
                                    const PreparedTextRun* text_run) noexcept {
    switch (cmd.kind) {
        case GRAVITY_PAINT_BOX_SHADOW: {
            if (!cmd.box_shadow.has_shadow || cmd.box_shadow.color.a == 0U) return GravityRect{};
            if (cmd.shadow_inset) return intersect_rect(cmd.rect, active_clip);
            const float expand = std::max(0.0F, cmd.box_shadow.spread_px) + cmd.box_shadow.blur_px;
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
        case GRAVITY_PAINT_RADIAL_GRADIENT:
        case GRAVITY_PAINT_CONIC_GRADIENT:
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
        case GRAVITY_PAINT_TEXT_SHADOW: {
            if (text_run == nullptr) return GravityRect{};
            const float pad = cmd.text_shadow.blur_px * kBlurSigmaRadiusMult;
            const GravityRect sb{
                text_run->bounds.x + cmd.text_shadow.offset_x_px - pad,
                text_run->bounds.y + cmd.text_shadow.offset_y_px - pad,
                text_run->bounds.width + 2.0F * pad,
                text_run->bounds.height + 2.0F * pad};
            return intersect_rect(sb, active_clip);
        }
        case GRAVITY_PAINT_TEXT_DECORATION: {
            if (cmd.text_decoration_line == 0U || cmd.color.a == 0U) return GravityRect{};
            const float fs = cmd.font_size_px > 0.0F ? cmd.font_size_px
                                                     : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
            const float thick = std::max(kTextDecMinThickPx, std::floor(fs / kTextDecScaleDen + kHalf));
            const GravityRect expanded{
                cmd.rect.x, cmd.rect.y, cmd.rect.width,
                cmd.rect.height + thick + std::max(kTextDecMinThickPx, fs * kTextDecUnderlineGapFrac)};
            return intersect_rect(expanded, active_clip);
        }
        case GRAVITY_PAINT_PUSH_BACKDROP_FILTER:
            return intersect_rect(cmd.rect, active_clip);
        default:
            return GravityRect{};
    }
}

GravityRect compute_transformed_dst_bounds(const GravityRect& src_bounds,
                                           const GravityCssTransform2D& xf,
                                           const GravityCssTransform3D& xf3d,
                                           const GravityRect& origin_rect,
                                           bool has_origin = false,
                                           float origin_off_x = 0.0F,
                                           float origin_off_y = 0.0F) noexcept;

PreparedScene prepare_scene(const GravityDisplayList* list,
                            const GravityRect& base_clip,
                            const GravityRasterizeOptions* opts) {
    PreparedScene scene;
    const size_t n = gravity_display_list_command_count(list);
    scene.cmds.resize(n);

    std::vector<GravityRect> clip_stack{base_clip};
    std::vector<std::pair<bool, uint32_t>> shape_stack;
    struct LayerEntry {
        GravityPaintOpKind push_kind = GRAVITY_PAINT_PUSH_OPACITY;
        size_t push_idx = 0U;
    };
    std::vector<LayerEntry> layer_stack;
    std::vector<std::vector<GravityRect>> saved_clips;
    std::vector<std::vector<std::pair<bool, uint32_t>>> saved_shapes;

    for (size_t i = 0U; i < n; ++i) {
        GravityPaintCommand cmd{};
        gravity_display_list_get_command(list, i, &cmd);
        PreparedCommand& pc = scene.cmds[i];
        pc.cmd = cmd;
        pc.active_clip = clip_stack.back();
        for (const auto& sp : shape_stack) {
            if (sp.first) pc.clip_shape_indices.push_back(sp.second);
        }

        switch (cmd.kind) {
            case GRAVITY_PAINT_PUSH_CLIP: {
                clip_stack.push_back(intersect_rect(clip_stack.back(), cmd.rect));
                const bool has_r = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                                    cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
                if (has_r) {
                    const uint32_t sid = static_cast<uint32_t>(scene.clip_shapes.size());
                    scene.clip_shapes.push_back(ClipShape{false, cmd.rect, cmd.radii, {}});
                    shape_stack.emplace_back(true, sid);
                } else {
                    shape_stack.emplace_back(false, 0U);
                }
                break;
            }
            case GRAVITY_PAINT_POP_CLIP:
                if (clip_stack.size() > 1U) {
                    clip_stack.pop_back();
                    if (!shape_stack.empty()) shape_stack.pop_back();
                }
                break;
            case GRAVITY_PAINT_PUSH_CLIP_PATH: {
                clip_stack.push_back(intersect_rect(clip_stack.back(), cmd.rect));
                if (cmd.clip_path.kind != GRAVITY_CLIP_PATH_NONE) {
                    const uint32_t sid = static_cast<uint32_t>(scene.clip_shapes.size());
                    scene.clip_shapes.push_back(ClipShape{true, cmd.rect, {}, cmd.clip_path});
                    shape_stack.emplace_back(true, sid);
                } else {
                    shape_stack.emplace_back(false, 0U);
                }
                break;
            }
            case GRAVITY_PAINT_POP_CLIP_PATH:
                if (clip_stack.size() > 1U) {
                    clip_stack.pop_back();
                    if (!shape_stack.empty()) shape_stack.pop_back();
                }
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
                        if (scene.cmds[pidx].subtree_has_offscreen) {
                            scene.cmds[parent_idx].subtree_has_offscreen = true;
                        }
                    }
                }
                break;
            case GRAVITY_PAINT_PUSH_LAYER_FX:
                for (const LayerEntry& le : layer_stack) {
                    scene.cmds[le.push_idx].subtree_has_offscreen = true;
                }
                layer_stack.push_back(LayerEntry{GRAVITY_PAINT_PUSH_LAYER_FX, i});
                break;
            case GRAVITY_PAINT_POP_LAYER_FX:
                if (!layer_stack.empty() && layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_LAYER_FX) {
                    const size_t pidx = layer_stack.back().push_idx;
                    layer_stack.pop_back();
                    scene.cmds[pidx].match_idx = static_cast<int32_t>(i);
                    pc.match_idx = static_cast<int32_t>(pidx);
                    if (!layer_stack.empty()) {
                        scene.cmds[layer_stack.back().push_idx].bounds =
                            union_rect(scene.cmds[layer_stack.back().push_idx].bounds,
                                       scene.cmds[pidx].bounds);
                        scene.cmds[layer_stack.back().push_idx].subtree_has_offscreen = true;
                    }
                }
                break;
            case GRAVITY_PAINT_PUSH_TRANSFORM:
                for (const LayerEntry& le : layer_stack) {
                    scene.cmds[le.push_idx].subtree_has_offscreen = true;
                }
                layer_stack.push_back(LayerEntry{GRAVITY_PAINT_PUSH_TRANSFORM, i});
                /* CSS Transforms 1 §2: ancestor clips apply post-transform at POP_TRANSFORM, not in local space. */
                saved_clips.push_back(clip_stack);
                saved_shapes.push_back(shape_stack);
                if (!cmd.transform_3d.has_3d) {
                    const float det_s = std::fabs(cmd.transform.a * cmd.transform.d -
                                                  cmd.transform.b * cmd.transform.c);
                    if (det_s > kDetEps && det_s < 1.0F && cmd.rect.width > 0.0F && cmd.rect.height > 0.0F) {
                        clip_stack = {union_rect(clip_stack.back(), cmd.rect)};
                        shape_stack.clear();
                    }
                }
                break;
            case GRAVITY_PAINT_POP_TRANSFORM:
                if (!layer_stack.empty() && layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_TRANSFORM) {
                    const size_t pidx = layer_stack.back().push_idx;
                    layer_stack.pop_back();
                    if (!saved_clips.empty()) {
                        clip_stack = std::move(saved_clips.back());
                        saved_clips.pop_back();
                    }
                    if (!saved_shapes.empty()) {
                        shape_stack = std::move(saved_shapes.back());
                        saved_shapes.pop_back();
                    }
                    pc.active_clip = clip_stack.back();
                    scene.cmds[pidx].match_idx = static_cast<int32_t>(i);
                    pc.match_idx = static_cast<int32_t>(pidx);
                    GravityRect tx_bounds = scene.cmds[pidx].bounds;
                    if (tx_bounds.width > 0.0F && tx_bounds.height > 0.0F) {
                        tx_bounds = intersect_rect(
                            compute_transformed_dst_bounds(
                                tx_bounds, scene.cmds[pidx].cmd.transform,
                                scene.cmds[pidx].cmd.transform_3d, scene.cmds[pidx].cmd.rect,
                                scene.cmds[pidx].cmd.has_transform_origin,
                                scene.cmds[pidx].cmd.transform_origin_x,
                                scene.cmds[pidx].cmd.transform_origin_y),
                            pc.active_clip);
                    }
                    if (!layer_stack.empty()) {
                        scene.cmds[layer_stack.back().push_idx].bounds =
                            union_rect(scene.cmds[layer_stack.back().push_idx].bounds, tx_bounds);
                        scene.cmds[layer_stack.back().push_idx].subtree_has_offscreen = true;
                    }
                }
                break;
            case GRAVITY_PAINT_DRAW_TEXT:
            case GRAVITY_PAINT_TEXT_SHADOW: {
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
    const ClipMaskView clip_mask{
        scene.clip_shapes.data(),
        pc.clip_shape_indices.empty() ? nullptr : pc.clip_shape_indices.data(),
        pc.clip_shape_indices.size()};
    const ClipMaskView* mask_ptr = clip_mask.empty() ? nullptr : &clip_mask;

    switch (pc.cmd.kind) {
        case GRAVITY_PAINT_BOX_SHADOW:
            draw_box_shadow_aa(surf, pc.cmd, scissor, use_simd, mask_ptr);
            break;
        case GRAVITY_PAINT_FILL_RECT:
            fill_rect_aa(surf, pc.cmd.rect, pc.cmd.radii, pc.cmd.color, scissor, use_simd, mask_ptr);
            break;
        case GRAVITY_PAINT_LINEAR_GRADIENT:
        case GRAVITY_PAINT_RADIAL_GRADIENT:
        case GRAVITY_PAINT_CONIC_GRADIENT:
            fill_gradient_aa(surf, pc.cmd, scissor, use_simd, mask_ptr);
            break;
        case GRAVITY_PAINT_DRAW_IMAGE:
            draw_image_bilinear(surf, pc.cmd, scissor, mask_ptr);
            break;
        case GRAVITY_PAINT_STROKE_BORDER:
            stroke_border_aa(surf, pc.cmd, scissor, use_simd, mask_ptr);
            break;
        case GRAVITY_PAINT_TEXT_SHADOW:
            if (pc.text_idx < scene.text_runs.size()) {
                draw_text_shadow_aa(
                    surf, pc.cmd, scene.text_runs[pc.text_idx], scene.glyph_alpha_pool, scissor, use_simd, mask_ptr);
            }
            break;
        case GRAVITY_PAINT_DRAW_TEXT:
            if (pc.text_idx < scene.text_runs.size()) {
                draw_prepared_text_run(
                    surf, pc.cmd, scene.text_runs[pc.text_idx], scene.glyph_alpha_pool, scissor, use_simd, mask_ptr);
            }
            break;
        case GRAVITY_PAINT_TEXT_DECORATION:
            draw_text_decoration_aa(surf, pc.cmd, scissor, use_simd, mask_ptr);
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
                                           const GravityCssTransform3D& xf3d,
                                           const GravityRect& origin_rect,
                                           bool has_origin,
                                           float origin_off_x,
                                           float origin_off_y) noexcept {
    if (src_bounds.width <= 0.0F || src_bounds.height <= 0.0F) return GravityRect{};
    const float ox = has_origin ? (origin_rect.x + origin_off_x)
                                : (origin_rect.x + origin_rect.width * kHalf);
    const float oy = has_origin ? (origin_rect.y + origin_off_y)
                                : (origin_rect.y + origin_rect.height * kHalf);
    const float sx[2]{src_bounds.x - kTransformMarginPx, src_bounds.x + src_bounds.width + kTransformMarginPx};
    const float sy[2]{src_bounds.y - kTransformMarginPx, src_bounds.y + src_bounds.height + kTransformMarginPx};
    float min_x = 0.0F, min_y = 0.0F, max_x = 0.0F, max_y = 0.0F;
    bool first = true;
    for (float y : sy) {
        for (float x : sx) {
            const float dx = x - ox;
            const float dy = y - oy;
            float tx = ox + xf.tx + xf.a * dx + xf.c * dy;
            float ty = oy + xf.ty + xf.b * dx + xf.d * dy;
            if (xf3d.has_3d) {
                const float* m = xf3d.m;
                const float w = std::max(kPerspWMin, m[12] * dx + m[13] * dy + m[15]);
                tx = ox + (m[0] * dx + m[1] * dy + m[3]) / w;
                ty = oy + (m[4] * dx + m[5] * dy + m[7]) / w;
            }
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
                               const PixelSurface& src_surf,
                               const GravityCssTransform2D& xf,
                               const GravityCssTransform3D& xf3d,
                               const GravityRect& origin_rect,
                               const GravityRect& src_bounds,
                               const GravityRect& clip,
                               const GravityJobSystemPort& job_sys,
                               bool has_origin = false,
                               float origin_off_x = 0.0F,
                               float origin_off_y = 0.0F) {
    /* Build 3x3 planar homography H mapping (dx, dy, 1) -> (x', y', w') */
    std::array<float, 9> h{};
    if (xf3d.has_3d) {
        const float* m = xf3d.m;
        h = {m[0], m[1], m[3], m[4], m[5], m[7], m[12], m[13], m[15]};
    } else {
        h = {xf.a, xf.c, xf.tx, xf.b, xf.d, xf.ty, 0.0F, 0.0F, 1.0F};
    }

    const float c00 = h[4] * h[8] - h[5] * h[7];
    const float c01 = -(h[3] * h[8] - h[5] * h[6]);
    const float c02 = h[3] * h[7] - h[4] * h[6];
    const float det = h[0] * c00 + h[1] * c01 + h[2] * c02;
    if (std::fabs(det) <= kDetEps) return;
    const float inv_det = 1.0F / det;
    const std::array<float, 9> h_inv{
        c00 * inv_det,
        -(h[1] * h[8] - h[2] * h[7]) * inv_det,
        (h[1] * h[5] - h[2] * h[4]) * inv_det,
        c01 * inv_det,
        (h[0] * h[8] - h[2] * h[6]) * inv_det,
        -(h[0] * h[5] - h[2] * h[3]) * inv_det,
        c02 * inv_det,
        -(h[0] * h[7] - h[1] * h[6]) * inv_det,
        (h[0] * h[4] - h[1] * h[3]) * inv_det};

    const float ox = has_origin ? (origin_rect.x + origin_off_x)
                                : (origin_rect.x + origin_rect.width * kHalf);
    const float oy = has_origin ? (origin_rect.y + origin_off_y)
                                : (origin_rect.y + origin_rect.height * kHalf);
    const GravityRect full{
        static_cast<float>(parent.origin_x), static_cast<float>(parent.origin_y),
        static_cast<float>(parent.width), static_cast<float>(parent.height)};
    const GravityRect dst_rect =
        intersect_rect(intersect_rect(full, clip),
                       compute_transformed_dst_bounds(src_bounds, xf, xf3d, origin_rect,
                                                      has_origin, origin_off_x, origin_off_y));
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
        (!xf3d.has_3d && std::fabs(xf.a - 1.0F) <= kDetEps && std::fabs(xf.d - 1.0F) <= kDetEps &&
         std::fabs(xf.b) <= kDetEps && std::fabs(xf.c) <= kDetEps);
    const bool axis_aligned =
        (!xf3d.has_3d && std::fabs(xf.b) <= kDetEps && std::fabs(xf.c) <= kDetEps);
    auto is_exact_int_scale = [](float s) noexcept -> bool {
        const float a = std::fabs(s);
        return a >= 2.0F - kDetEps && std::fabs(a - std::round(a)) <= kDetEps;
    };
    const bool exact_int_upscale =
        (axis_aligned && !pure_translate && is_exact_int_scale(xf.a) && is_exact_int_scale(xf.d));

    struct WarpCtx {
        const PixelSurface& parent;
        const PixelSurface& src_surf;
        std::array<float, 9> h_inv;
        float tx;
        float ty;
        float ox;
        float oy;
        float clamp_x0;
        float clamp_y0;
        float clamp_x1;
        float clamp_y1;
        bool use_rect_clamp;
        bool pure_translate;
        bool axis_aligned;
        bool exact_int_upscale;
        int bx0;
        int by0;
        int bx1;
        int by1;
        int32_t tx0;
        int32_t ty0;
        int32_t tiles_x;
    } wctx{parent, src_surf, h_inv, xf.tx, xf.ty, ox, oy,
           origin_rect.x - static_cast<float>(src_surf.origin_x),
           origin_rect.y - static_cast<float>(src_surf.origin_y),
           origin_rect.x + origin_rect.width - static_cast<float>(src_surf.origin_x),
           origin_rect.y + origin_rect.height - static_cast<float>(src_surf.origin_y),
           (axis_aligned && !pure_translate && origin_rect.width >= 1.0F && origin_rect.height >= 1.0F &&
            src_bounds.x >= origin_rect.x - kHalf && src_bounds.y >= origin_rect.y - kHalf &&
            src_bounds.x + src_bounds.width <= origin_rect.x + origin_rect.width + kHalf &&
            src_bounds.y + src_bounds.height <= origin_rect.y + origin_rect.height + kHalf),
           pure_translate, axis_aligned, exact_int_upscale,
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
                        sx = static_cast<float>(px) - c->tx;
                        sy = static_cast<float>(py) - c->ty;
                    } else {
                        const float dx = (static_cast<float>(px) + kHalf) - c->ox;
                        const float dy = (static_cast<float>(py) + kHalf) - c->oy;
                        const float sw = c->h_inv[6] * dx + c->h_inv[7] * dy + c->h_inv[8];
                        if (sw <= kPerspWMin) continue;
                        sx = c->ox + (c->h_inv[0] * dx + c->h_inv[1] * dy + c->h_inv[2]) / sw - kHalf;
                        sy = c->oy + (c->h_inv[3] * dx + c->h_inv[4] * dy + c->h_inv[5]) / sw - kHalf;
                    }
                    float lsx = sx - static_cast<float>(c->src_surf.origin_x);
                    float lsy = sy - static_cast<float>(c->src_surf.origin_y);
                    const float max_x = static_cast<float>(c->src_surf.width - 1U);
                    const float max_y = static_cast<float>(c->src_surf.height - 1U);
                    if (c->axis_aligned && !c->pure_translate) {
                        /* Clamp outer half-texel on axis-aligned scale so pixel centers inside the box don't bleed or drop. */
                        const float lx0 = c->use_rect_clamp ? std::max(0.0F, c->clamp_x0) : 0.0F;
                        const float ly0 = c->use_rect_clamp ? std::max(0.0F, c->clamp_y0) : 0.0F;
                        const float lx1 = c->use_rect_clamp ? std::min(static_cast<float>(c->src_surf.width), c->clamp_x1)
                                                            : static_cast<float>(c->src_surf.width);
                        const float ly1 = c->use_rect_clamp ? std::min(static_cast<float>(c->src_surf.height), c->clamp_y1)
                                                            : static_cast<float>(c->src_surf.height);
                        if (lsx < lx0 - kHalf || lsy < ly0 - kHalf ||
                            lsx >= lx1 - kHalf || lsy >= ly1 - kHalf) {
                            continue;
                        }
                        lsx = std::clamp(lsx, lx0, std::max(lx0, std::min(max_x, lx1 - 1.0F)));
                        lsy = std::clamp(lsy, ly0, std::max(ly0, std::min(max_y, ly1 - 1.0F)));
                    } else if (lsx < 0.0F || lsy < 0.0F || lsx > max_x || lsy > max_y) {
                        continue;
                    }
                    if (c->exact_int_upscale) {
                        /* Integer axis-aligned upscale: sample the exact containing source texel
                           without bilinear bleed across hard internal color boundaries. */
                        const float scx = sx + kHalf - static_cast<float>(c->src_surf.origin_x);
                        const float scy = sy + kHalf - static_cast<float>(c->src_surf.origin_y);
                        const int ix = static_cast<int>(std::floor(scx));
                        const int iy = static_cast<int>(std::floor(scy));
                        if (ix < 0 || iy < 0 ||
                            ix >= static_cast<int>(c->src_surf.width) ||
                            iy >= static_cast<int>(c->src_surf.height)) {
                            continue;
                        }
                        const uint8_t* sp = c->src_surf.rgba +
                            (static_cast<size_t>(iy) * c->src_surf.stride_px + static_cast<size_t>(ix)) *
                                kRgbaBytesPerPixel;
                        if (sp[3] == 0U) continue;
                        gravity::paint_internal::blend_pixel_scalar(
                            surface_pixel_ptr(c->parent, px, py),
                            GravityCssColor{sp[0], sp[1], sp[2], sp[3]}, 1.0F);
                        continue;
                    }
                    static constexpr float kAreaBoxMinInvScale = 1.05F;
                    static constexpr float kAreaBoxMaxFootprint = 16.0F;
                    if (c->axis_aligned && !c->pure_translate &&
                        (std::fabs(c->h_inv[0]) > kAreaBoxMinInvScale ||
                         std::fabs(c->h_inv[4]) > kAreaBoxMinInvScale)) {
                        /* Exact premultiplied area box filter for axis-aligned minification (Nyquist anti-aliasing). */
                        const float inv_sx = std::min(kAreaBoxMaxFootprint, std::fabs(c->h_inv[0]));
                        const float inv_sy = std::min(kAreaBoxMaxFootprint, std::fabs(c->h_inv[4]));
                        const float scx = sx + kHalf - static_cast<float>(c->src_surf.origin_x);
                        const float scy = sy + kHalf - static_cast<float>(c->src_surf.origin_y);
                        const float fx0 = scx - inv_sx * kHalf;
                        const float fx1 = scx + inv_sx * kHalf;
                        const float fy0 = scy - inv_sy * kHalf;
                        const float fy1 = scy + inv_sy * kHalf;
                        const int ix0 = std::max(0, static_cast<int>(std::floor(fx0)));
                        const int iy0 = std::max(0, static_cast<int>(std::floor(fy0)));
                        const int ix1 = std::min(static_cast<int>(c->src_surf.width), static_cast<int>(std::ceil(fx1)));
                        const int iy1 = std::min(static_cast<int>(c->src_surf.height), static_cast<int>(std::ceil(fy1)));
                        const float area = inv_sx * inv_sy;
                        if (ix1 > ix0 && iy1 > iy0 && area > kDetEps) {
                            float acc_r = 0.0F, acc_g = 0.0F, acc_b = 0.0F, acc_a = 0.0F;
                            for (int iy = iy0; iy < iy1; ++iy) {
                                const float wy = std::min(static_cast<float>(iy + 1), fy1) -
                                                 std::max(static_cast<float>(iy), fy0);
                                if (wy <= 0.0F) continue;
                                const uint8_t* row = c->src_surf.rgba +
                                    static_cast<size_t>(iy) * c->src_surf.stride_px * kRgbaBytesPerPixel;
                                for (int ix = ix0; ix < ix1; ++ix) {
                                    const float wx = std::min(static_cast<float>(ix + 1), fx1) -
                                                     std::max(static_cast<float>(ix), fx0);
                                    if (wx <= 0.0F) continue;
                                    const uint8_t* sp = row + static_cast<size_t>(ix) * kRgbaBytesPerPixel;
                                    if (sp[3] == 0U) continue;
                                    const float wt = wx * wy;
                                    const float pa = static_cast<float>(sp[3]) * wt;
                                    acc_r += static_cast<float>(sp[0]) * pa;
                                    acc_g += static_cast<float>(sp[1]) * pa;
                                    acc_b += static_cast<float>(sp[2]) * pa;
                                    acc_a += pa;
                                }
                            }
                            const float out_a = acc_a / area;
                            if (out_a > kHalf) {
                                const GravityCssColor src{
                                    static_cast<uint8_t>(std::clamp(std::lround(acc_r / acc_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX))),
                                    static_cast<uint8_t>(std::clamp(std::lround(acc_g / acc_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX))),
                                    static_cast<uint8_t>(std::clamp(std::lround(acc_b / acc_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX))),
                                    static_cast<uint8_t>(std::clamp(std::lround(out_a), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)))};
                                gravity::paint_internal::blend_pixel_scalar(
                                    surface_pixel_ptr(c->parent, px, py), src, 1.0F);
                            }
                        }
                        continue;
                    }
                    const int sx0 = static_cast<int>(std::floor(lsx));
                    const int sy0 = static_cast<int>(std::floor(lsy));
                    const int sx1 = std::min(static_cast<int>(c->src_surf.width) - 1, sx0 + 1);
                    const int sy1 = std::min(static_cast<int>(c->src_surf.height) - 1, sy0 + 1);
                    const float fx = lsx - static_cast<float>(sx0);
                    const float fy = lsy - static_cast<float>(sy0);
                    auto sptr = [&](int x, int y) -> const uint8_t* {
                        return c->src_surf.rgba +
                               (static_cast<size_t>(y) * c->src_surf.stride_px + static_cast<size_t>(x)) *
                                   kRgbaBytesPerPixel;
                    };
                    const uint8_t* p00 = sptr(sx0, sy0);
                    const uint8_t* p10 = sptr(sx1, sy0);
                    const uint8_t* p01 = sptr(sx0, sy1);
                    const uint8_t* p11 = sptr(sx1, sy1);
                    if ((p00[3] | p10[3] | p01[3] | p11[3]) == 0U) continue;

                    const float w00 = (1.0F - fx) * (1.0F - fy);
                    const float w10 = fx * (1.0F - fy);
                    const float w01 = (1.0F - fx) * fy;
                    const float w11 = fx * fy;
                    const float ba = p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11;
                    if (ba <= kHalf) continue;
                    const float pr = (p00[0] * p00[3] * w00 + p10[0] * p10[3] * w10 +
                                      p01[0] * p01[3] * w01 + p11[0] * p11[3] * w11) / ba;
                    const float pg = (p00[1] * p00[3] * w00 + p10[1] * p10[3] * w10 +
                                      p01[1] * p01[3] * w01 + p11[1] * p11[3] * w11) / ba;
                    const float pb = (p00[2] * p00[3] * w00 + p10[2] * p10[3] * w10 +
                                      p01[2] * p01[3] * w01 + p11[2] * p11[3] * w11) / ba;
                    const GravityCssColor src{
                        static_cast<uint8_t>(std::clamp(std::lround(pr), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX))),
                        static_cast<uint8_t>(std::clamp(std::lround(pg), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX))),
                        static_cast<uint8_t>(std::clamp(std::lround(pb), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX))),
                        static_cast<uint8_t>(std::clamp(std::lround(ba), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)))};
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
            if (pc.subtree_has_offscreen && pc.match_idx > static_cast<int32_t>(i)) {
                flush_seg(i);
                const size_t pop_idx = static_cast<size_t>(pc.match_idx);
                if (pc.bounds.width > 0.0F && pc.bounds.height > 0.0F) {
                    std::vector<uint8_t> off(
                        static_cast<size_t>(dst.width) * static_cast<size_t>(dst.height) *
                            kRgbaBytesPerPixel,
                        0U);
                    const PixelSurface off_surf{
                        off.data(), dst.origin_x, dst.origin_y, dst.width, dst.height, dst.width};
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
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_BACKDROP_FILTER) {
            flush_seg(i);
            const float bpad =
                std::min(pc.cmd.filter.blur_px,
                         static_cast<float>(GRAVITY_CSS_BACKDROP_MAX_BLUR_PX)) *
                kBlurSigmaRadiusMult;
            const GravityRect expand_r{
                pc.cmd.rect.x - bpad, pc.cmd.rect.y - bpad,
                pc.cmd.rect.width + 2.0F * bpad, pc.cmd.rect.height + 2.0F * bpad};
            int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
            int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;
            const GravityRect full_dst{
                static_cast<float>(dst.origin_x), static_cast<float>(dst.origin_y),
                static_cast<float>(dst.width), static_cast<float>(dst.height)};
            if (pc.cmd.rect.width > 0.0F && pc.cmd.rect.height > 0.0F &&
                compute_clipped_bounds(dst, expand_r, full_dst, sx0, sy0, sx1, sy1) &&
                compute_clipped_bounds(dst, pc.cmd.rect, pc.active_clip, dx0, dy0, dx1, dy1)) {
                const uint32_t sw = static_cast<uint32_t>(sx1 - sx0);
                const uint32_t sh = static_cast<uint32_t>(sy1 - sy0);
                std::vector<uint8_t> off(
                    static_cast<size_t>(sw) * static_cast<size_t>(sh) * kRgbaBytesPerPixel, 0U);
                for (int y = sy0; y < sy1; ++y) {
                    const size_t dst_row =
                        (static_cast<size_t>(y - dst.origin_y) * dst.stride_px +
                         static_cast<size_t>(sx0 - dst.origin_x)) *
                        kRgbaBytesPerPixel;
                    const size_t off_row = static_cast<size_t>(y - sy0) * sw * kRgbaBytesPerPixel;
                    std::memcpy(off.data() + off_row, dst.rgba + dst_row,
                                static_cast<size_t>(sw) * kRgbaBytesPerPixel);
                }
                const PixelSurface off_surf{off.data(), sx0, sy0, sw, sh, sw};
                apply_layer_fx_surface(off_surf, pc.cmd);

                const ClipMaskView mask_v{
                    scene.clip_shapes.data(),
                    pc.clip_shape_indices.empty() ? nullptr : pc.clip_shape_indices.data(),
                    pc.clip_shape_indices.size()};
                const ClipMaskView* mp = mask_v.empty() ? nullptr : &mask_v;
                for (int y = dy0; y < dy1; ++y) {
                    const float fcy = static_cast<float>(y) + kHalf;
                    for (int x = dx0; x < dx1; ++x) {
                        const float fcx = static_cast<float>(x) + kHalf;
                        float cov = pixel_box_coverage(fcx, fcy, pc.cmd.rect, pc.cmd.radii, true);
                        if (mp != nullptr && cov > 0.0F) {
                            cov *= eval_clip_mask(fcx, fcy, mp);
                        }
                        if (cov <= 0.0F) continue;
                        const size_t si =
                            (static_cast<size_t>(y - sy0) * sw + static_cast<size_t>(x - sx0)) *
                            kRgbaBytesPerPixel;
                        const size_t di =
                            (static_cast<size_t>(y - dst.origin_y) * dst.stride_px +
                             static_cast<size_t>(x - dst.origin_x)) *
                            kRgbaBytesPerPixel;
                        if (cov >= 1.0F - kAlphaEps) {
                            std::memcpy(dst.rgba + di, off.data() + si, kRgbaBytesPerPixel);
                        } else {
                            for (size_t c_ch = 0U; c_ch < kRgbaBytesPerPixel; ++c_ch) {
                                const float bv = static_cast<float>(dst.rgba[di + c_ch]);
                                const float fv = static_cast<float>(off[si + c_ch]);
                                dst.rgba[di + c_ch] = static_cast<uint8_t>(std::clamp(
                                    std::lround(bv + (fv - bv) * cov), 0L,
                                    static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                            }
                        }
                    }
                }
            }
            seg_start = i + 1U;
            seg_bounds = GravityRect{};
            continue;
        }
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_LAYER_FX) {
            flush_seg(i);
            if (pc.match_idx > static_cast<int32_t>(i)) {
                const size_t pop_idx = static_cast<size_t>(pc.match_idx);
                const float ds_pad = pc.cmd.filter.has_drop_shadow
                                         ? (std::max(std::fabs(pc.cmd.filter.drop_shadow.offset_x_px),
                                                     std::fabs(pc.cmd.filter.drop_shadow.offset_y_px)) +
                                            pc.cmd.filter.drop_shadow.blur_px * kBlurSigmaRadiusMult)
                                         : 0.0F;
                const float fpad = pc.cmd.filter.blur_px * kBlurSigmaRadiusMult + ds_pad;
                const GravityRect fx_raw{
                    pc.bounds.x - fpad, pc.bounds.y - fpad,
                    pc.bounds.width + 2.0F * fpad, pc.bounds.height + 2.0F * fpad};
                int fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
                if (pc.bounds.width > 0.0F && pc.bounds.height > 0.0F &&
                    compute_clipped_bounds(dst, fx_raw, scene.cmds[pop_idx].active_clip, fx0, fy0, fx1, fy1)) {
                    const uint32_t fw = static_cast<uint32_t>(fx1 - fx0);
                    const uint32_t fh = static_cast<uint32_t>(fy1 - fy0);
                    std::vector<uint8_t> off(
                        static_cast<size_t>(fw) * static_cast<size_t>(fh) * kRgbaBytesPerPixel, 0U);
                    const PixelSurface off_surf{off.data(), fx0, fy0, fw, fh, fw};
                    rasterize_range(off_surf, scene, i + 1U, pop_idx, use_simd, job_sys);
                    apply_layer_fx_surface(off_surf, pc.cmd);
                    composite_opacity_surface(dst, off_surf, scene.cmds[pop_idx].active_clip,
                                              1.0F, use_simd, pc.cmd.blend_mode);
                }
                i = pop_idx;
                seg_start = pop_idx + 1U;
                seg_bounds = GravityRect{};
                continue;
            }
        }
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_TRANSFORM) {
            flush_seg(i);
            if (pc.match_idx > static_cast<int32_t>(i)) {
                const size_t pop_idx = static_cast<size_t>(pc.match_idx);
                if (pc.bounds.width > 0.0F && pc.bounds.height > 0.0F) {
                    /* Size offscreen buffer to cover oversized pre-transform boxes (e.g. width:200% with scale(0.1)). */
                    constexpr uint32_t kMaxTransformOffscreenDim = 4096U;
                    constexpr size_t kMaxTransformOffscreenPixels = 4U * 1024U * 1024U;
                    int32_t ox0 = dst.origin_x;
                    int32_t oy0 = dst.origin_y;
                    int32_t ox1 = dst.origin_x + static_cast<int32_t>(dst.width);
                    int32_t oy1 = dst.origin_y + static_cast<int32_t>(dst.height);
                    const float det_s = std::fabs(pc.cmd.transform.a * pc.cmd.transform.d -
                                                  pc.cmd.transform.b * pc.cmd.transform.c);
                    if (!pc.cmd.transform_3d.has_3d && det_s > kDetEps && det_s < 1.0F &&
                        pc.cmd.rect.width > 0.0F && pc.cmd.rect.height > 0.0F) {
                        const int32_t rx0 = std::min(ox0, static_cast<int32_t>(std::floor(pc.cmd.rect.x)));
                        const int32_t ry0 = std::min(oy0, static_cast<int32_t>(std::floor(pc.cmd.rect.y)));
                        const int32_t rx1 = std::max(ox1, static_cast<int32_t>(std::ceil(pc.cmd.rect.x + pc.cmd.rect.width)));
                        const int32_t ry1 = std::max(oy1, static_cast<int32_t>(std::ceil(pc.cmd.rect.y + pc.cmd.rect.height)));
                        const int64_t rw = static_cast<int64_t>(rx1) - rx0;
                        const int64_t rh = static_cast<int64_t>(ry1) - ry0;
                        if (rw > 0 && rh > 0 &&
                            rw <= static_cast<int64_t>(kMaxTransformOffscreenDim) &&
                            rh <= static_cast<int64_t>(kMaxTransformOffscreenDim) &&
                            static_cast<size_t>(rw) * static_cast<size_t>(rh) <= kMaxTransformOffscreenPixels) {
                            ox0 = rx0; oy0 = ry0; ox1 = rx1; oy1 = ry1;
                        }
                    }
                    const uint32_t ow = static_cast<uint32_t>(ox1 - ox0);
                    const uint32_t oh = static_cast<uint32_t>(oy1 - oy0);
                    std::vector<uint8_t> off(
                        static_cast<size_t>(ow) * static_cast<size_t>(oh) * kRgbaBytesPerPixel, 0U);
                    const PixelSurface off_surf{off.data(), ox0, oy0, ow, oh, ow};
                    rasterize_range(off_surf, scene, i + 1U, pop_idx, use_simd, job_sys);
                    composite_transform_tiled(
                        dst, off_surf, pc.cmd.transform, pc.cmd.transform_3d, pc.cmd.rect, pc.bounds,
                        scene.cmds[pop_idx].active_clip, job_sys,
                        pc.cmd.has_transform_origin, pc.cmd.transform_origin_x,
                        pc.cmd.transform_origin_y);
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

namespace {

constexpr uint32_t png_crc32_byte(uint32_t crc, uint8_t b) noexcept {
    uint32_t c = crc ^ static_cast<uint32_t>(b);
    for (int i = 0; i < 8; ++i) {
        c = ((c & 1U) != 0U) ? ((c >> 1U) ^ static_cast<uint32_t>(GRAVITY_PNG_CRC32_POLY))
                             : (c >> 1U);
    }
    return c;
}

constexpr auto kPngCrc32Table = []() {
    std::array<uint32_t, 256U> tbl{};
    for (uint32_t n = 0U; n < 256U; ++n) {
        tbl[n] = png_crc32_byte(0U, static_cast<uint8_t>(n));
    }
    return tbl;
}();

uint32_t png_crc32_update(uint32_t crc, const uint8_t* data, size_t len) noexcept {
    uint32_t c = crc;
    for (size_t i = 0U; i < len; ++i) {
        c = kPngCrc32Table[(c ^ data[i]) & 0xFFU] ^ (c >> 8U);
    }
    return c;
}

void write_be32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    dst[3] = static_cast<uint8_t>(v & 0xFFU);
}

void write_le16(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
}

uint8_t* write_png_chunk_header(uint8_t* dst, const char type[4], uint32_t data_len) noexcept {
    write_be32(dst, data_len);
    std::memcpy(dst + GRAVITY_PNG_CHUNK_LEN_BYTES, type, GRAVITY_PNG_CHUNK_TYPE_BYTES);
    return dst + GRAVITY_PNG_CHUNK_LEN_BYTES + GRAVITY_PNG_CHUNK_TYPE_BYTES;
}

uint8_t* write_png_chunk_crc(uint8_t* chunk_type_ptr, uint32_t data_len) noexcept {
    const size_t crc_span = static_cast<size_t>(GRAVITY_PNG_CHUNK_TYPE_BYTES) + data_len;
    const uint32_t crc =
        png_crc32_update(static_cast<uint32_t>(GRAVITY_PNG_CRC32_INIT), chunk_type_ptr, crc_span) ^
        static_cast<uint32_t>(GRAVITY_PNG_CRC32_INIT);
    uint8_t* crc_ptr = chunk_type_ptr + crc_span;
    write_be32(crc_ptr, crc);
    return crc_ptr + GRAVITY_PNG_CHUNK_CRC_BYTES;
}

} /* namespace */

GravityStatus gravity_framebuffer_write_png(const GravityFramebuffer* fb,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_png) {
    if (fb == nullptr || out_png == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_png = GravityOwnedBuffer{};
    if (fb->width == 0U || fb->height == 0U || fb->rgba.empty()) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    constexpr size_t kChunkOverhead = static_cast<size_t>(GRAVITY_PNG_CHUNK_LEN_BYTES) +
                                      static_cast<size_t>(GRAVITY_PNG_CHUNK_TYPE_BYTES) +
                                      static_cast<size_t>(GRAVITY_PNG_CHUNK_CRC_BYTES);
    constexpr size_t kMaxBlock = static_cast<size_t>(GRAVITY_PNG_DEFLATE_MAX_STORED_BLOCK);

    size_t row_rgba_bytes = 0U;
    size_t row_raw_bytes = 0U;
    size_t raw_bytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(fb->width), kRgbaBytesPerPixel,
                                  &row_rgba_bytes) ||
        !gravity_checked_add_size(row_rgba_bytes, 1U, &row_raw_bytes) ||
        !gravity_checked_mul_size(row_raw_bytes, static_cast<size_t>(fb->height), &raw_bytes)) {
        return GRAVITY_ERR_OVERFLOW;
    }

    const size_t block_count = (raw_bytes + kMaxBlock - 1U) / kMaxBlock;
    size_t block_hdr_bytes = 0U;
    size_t idat_data_bytes = 0U;
    size_t tmp_bytes = 0U;
    size_t total_bytes = 0U;
    if (!gravity_checked_mul_size(block_count,
                                  static_cast<size_t>(GRAVITY_PNG_DEFLATE_BLOCK_HDR_BYTES),
                                  &block_hdr_bytes) ||
        !gravity_checked_add_size(static_cast<size_t>(GRAVITY_PNG_ZLIB_HEADER_BYTES),
                                  block_hdr_bytes, &tmp_bytes) ||
        !gravity_checked_add_size(tmp_bytes, raw_bytes, &tmp_bytes) ||
        !gravity_checked_add_size(tmp_bytes, static_cast<size_t>(GRAVITY_PNG_ADLER32_BYTES),
                                  &idat_data_bytes) ||
        idat_data_bytes > static_cast<size_t>(UINT32_MAX)) {
        return GRAVITY_ERR_OVERFLOW;
    }

    const size_t fixed_overhead = static_cast<size_t>(GRAVITY_PNG_SIGNATURE_BYTES) +
                                  (kChunkOverhead + static_cast<size_t>(GRAVITY_PNG_IHDR_DATA_BYTES)) +
                                  kChunkOverhead + /* IDAT framing */
                                  kChunkOverhead;  /* IEND framing */
    if (!gravity_checked_add_size(fixed_overhead, idat_data_bytes, &total_bytes)) {
        return GRAVITY_ERR_OVERFLOW;
    }

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    uint8_t* buf =
        static_cast<uint8_t*>(gravity_alloc_aligned(alloc, total_bytes, alignof(uint8_t)));
    if (buf == nullptr) return GRAVITY_ERR_OOM;

    static constexpr uint8_t kPngSig[GRAVITY_PNG_SIGNATURE_BYTES] = {
        0x89U, 'P', 'N', 'G', '\r', '\n', 0x1AU, '\n'};
    uint8_t* cursor = buf;
    std::memcpy(cursor, kPngSig, sizeof(kPngSig));
    cursor += sizeof(kPngSig);

    /* IHDR chunk */
    uint8_t* ihdr_type = cursor + GRAVITY_PNG_CHUNK_LEN_BYTES;
    uint8_t* ihdr_data =
        write_png_chunk_header(cursor, "IHDR", static_cast<uint32_t>(GRAVITY_PNG_IHDR_DATA_BYTES));
    write_be32(ihdr_data + 0U, fb->width);
    write_be32(ihdr_data + 4U, fb->height);
    ihdr_data[8] = static_cast<uint8_t>(GRAVITY_PNG_BIT_DEPTH_8);
    ihdr_data[9] = static_cast<uint8_t>(GRAVITY_PNG_COLOR_TYPE_RGBA);
    ihdr_data[10] = static_cast<uint8_t>(GRAVITY_PNG_COMPRESSION_DEFLATE);
    ihdr_data[11] = static_cast<uint8_t>(GRAVITY_PNG_FILTER_ADAPTIVE);
    ihdr_data[12] = static_cast<uint8_t>(GRAVITY_PNG_INTERLACE_NONE);
    cursor = write_png_chunk_crc(ihdr_type, static_cast<uint32_t>(GRAVITY_PNG_IHDR_DATA_BYTES));

    /* IDAT chunk: zlib header + stored DEFLATE blocks streaming scanlines + Adler-32 */
    uint8_t* idat_type = cursor + GRAVITY_PNG_CHUNK_LEN_BYTES;
    uint8_t* z = write_png_chunk_header(cursor, "IDAT", static_cast<uint32_t>(idat_data_bytes));
    *z++ = static_cast<uint8_t>(GRAVITY_PNG_ZLIB_CMF_DEFLATE_32K);
    *z++ = static_cast<uint8_t>(GRAVITY_PNG_ZLIB_FLG_FASTEST);

    constexpr uint32_t kAdlerMod = static_cast<uint32_t>(GRAVITY_PNG_ADLER32_MOD);
    uint32_t s1 = 1U;
    uint32_t s2 = 0U;
    size_t row_idx = 0U;
    size_t col_off = 0U; /* 0 == filter byte, 1..row_rgba_bytes == RGBA payload */
    size_t remaining = raw_bytes;
    while (remaining > 0U) {
        const size_t blen = (remaining < kMaxBlock) ? remaining : kMaxBlock;
        const bool is_final = (blen == remaining);
        *z++ = is_final ? 1U : 0U;
        const uint16_t len16 = static_cast<uint16_t>(blen);
        write_le16(z, len16);
        z += 2U;
        write_le16(z, static_cast<uint16_t>(~len16));
        z += 2U;

        size_t block_left = blen;
        while (block_left > 0U) {
            if (col_off == 0U) {
                const uint8_t fb_none = static_cast<uint8_t>(GRAVITY_PNG_FILTER_TYPE_NONE);
                *z++ = fb_none;
                s1 = (s1 + fb_none) % kAdlerMod;
                s2 = (s2 + s1) % kAdlerMod;
                col_off = 1U;
                --block_left;
                if (block_left == 0U) break;
            }
            const size_t row_left = row_raw_bytes - col_off;
            const size_t chunk = (block_left < row_left) ? block_left : row_left;
            const uint8_t* src = fb->rgba.data() + (row_idx * row_rgba_bytes) + (col_off - 1U);
            std::memcpy(z, src, chunk);
            for (size_t i = 0U; i < chunk; ++i) {
                s1 += src[i];
                if (s1 >= kAdlerMod) s1 -= kAdlerMod;
                s2 += s1;
                if (s2 >= kAdlerMod) s2 -= kAdlerMod;
            }
            z += chunk;
            col_off += chunk;
            block_left -= chunk;
            if (col_off == row_raw_bytes) {
                col_off = 0U;
                ++row_idx;
            }
        }
        remaining -= blen;
    }
    write_be32(z, (s2 << 16U) | s1);
    cursor = write_png_chunk_crc(idat_type, static_cast<uint32_t>(idat_data_bytes));

    /* IEND chunk */
    uint8_t* iend_type = cursor + GRAVITY_PNG_CHUNK_LEN_BYTES;
    (void)write_png_chunk_header(cursor, "IEND", 0U);
    cursor = write_png_chunk_crc(iend_type, 0U);

    out_png->data = buf;
    out_png->length = total_bytes;
    out_png->capacity = total_bytes;
    out_png->allocator = alloc;
    return GRAVITY_OK;
}

} /* extern "C" */
