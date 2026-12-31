#include "gravity/paint/paint.h"
#include "gravity/core/spec_constants.h"
#include "rasterizer_simd_internal.hpp"

namespace gravity::paint_internal {
void projective_sample_blend_span_scalar(uint8_t* dst_rgba,
                                         const uint8_t* src_rgba,
                                         uint32_t src_w,
                                         uint32_t src_h,
                                         uint32_t src_stride,
                                         size_t count,
                                         float u0, float du,
                                         float v0, float dv,
                                         float w0, float dw,
                                         float src_off_x,
                                         float src_off_y) noexcept;
void projective_sample_blend_span_simd(uint8_t* dst_rgba,
                                       const uint8_t* src_rgba,
                                       uint32_t src_w,
                                       uint32_t src_h,
                                       uint32_t src_stride,
                                       size_t count,
                                       float u0, float du,
                                       float v0, float dv,
                                       float w0, float dw,
                                       float src_off_x,
                                       float src_off_y) noexcept;
} /* namespace gravity::paint_internal */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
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

void scale_corner_radii_css(float w,
                            float h,
                            const GravityCssCornerRadii& r,
                            float& tl,
                            float& tr,
                            float& br,
                            float& bl) noexcept {
    /* CSS Backgrounds 3 §4.5: proportional corner overlap reduction. */
    tl = std::max(0.0F, r.top_left);
    tr = std::max(0.0F, r.top_right);
    br = std::max(0.0F, r.bottom_right);
    bl = std::max(0.0F, r.bottom_left);
    float f = 1.0F;
    if (tl + tr > w && (tl + tr) > 0.0F) f = std::min(f, w / (tl + tr));
    if (bl + br > w && (bl + br) > 0.0F) f = std::min(f, w / (bl + br));
    if (tl + bl > h && (tl + bl) > 0.0F) f = std::min(f, h / (tl + bl));
    if (tr + br > h && (tr + br) > 0.0F) f = std::min(f, h / (tr + br));
    tl *= f;
    tr *= f;
    br *= f;
    bl *= f;
}

float sd_rounded_box(float px,
                     float py,
                     float half_w,
                     float half_h,
                     const GravityCssCornerRadii& r) noexcept {
    float tl = 0.0F, tr = 0.0F, br = 0.0F, bl = 0.0F;
    scale_corner_radii_css(2.0F * half_w, 2.0F * half_h, r, tl, tr, br, bl);
    /* Disjoint-corner theorem: because tl+tr <= 2*half_w, bl+br <= 2*half_w,
       tl+bl <= 2*half_h, tr+br <= 2*half_h, the four corner squares are pairwise disjoint. */
    if (tl > 0.0F && px < -half_w + tl && py < -half_h + tl) {
        return std::hypot(px - (-half_w + tl), py - (-half_h + tl)) - tl;
    }
    if (tr > 0.0F && px > half_w - tr && py < -half_h + tr) {
        return std::hypot(px - (half_w - tr), py - (-half_h + tr)) - tr;
    }
    if (br > 0.0F && px > half_w - br && py > half_h - br) {
        return std::hypot(px - (half_w - br), py - (half_h - br)) - br;
    }
    if (bl > 0.0F && px < -half_w + bl && py > half_h - bl) {
        return std::hypot(px - (-half_w + bl), py - (half_h - bl)) - bl;
    }
    const float qx = std::fabs(px) - half_w;
    const float qy = std::fabs(py) - half_h;
    const float out_dist = std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F));
    const float in_dist = std::min(std::max(qx, qy), 0.0F);
    return out_dist + in_dist;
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
        float tl = 0.0F, tr = 0.0F, br = 0.0F, bl = 0.0F;
        scale_corner_radii_css(rect.width, rect.height, radii, tl, tr, br, bl);
        const float r_max = std::max({tl, tr, br, bl});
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
    bool is_border_area = false;
    GravityRect rect{};
    GravityCssCornerRadii radii{};
    GravityCssClipPath clip_path{};
    GravityEdgeSizes border_widths{};
    GravityCssBorderStyle border_styles[4]{};
};

struct ClipMaskView {
    const ClipShape* shapes = nullptr;
    const uint32_t* indices = nullptr;
    size_t count = 0U;
    bool empty() const noexcept { return count == 0U || shapes == nullptr || indices == nullptr; }
};

constexpr uint8_t kClipExtParamsTag = 0xFFU;
/* CSS Masking 1 §6.1: inline SVG <clipPath> path tags (point_count is unused on GRAVITY_CLIP_PATH_PATH). */
constexpr uint8_t kClipPathObjectBBoxTag = 0xFAU;
constexpr uint8_t kClipPathEmptyTag = 0xFBU;
constexpr float kClipRadModeClosestSide = 1.0F;
constexpr float kClipRadModeFarthestSide = 2.0F;
constexpr float kClipRadModeClosestCorner = 3.0F;
constexpr float kClipRadModeFarthestCorner = 4.0F;
/* CSS Masking 1 §7.10 Rec.709 sRGB luminance coefficients. */
constexpr float kMaskLumR = 0.2126F;
constexpr float kMaskLumG = 0.7152F;
constexpr float kMaskLumB = 0.0722F;

/* CSS Shapes 1 §3.1: elliptical corner rounded-box SDF with independent rx/ry per corner. */
float sd_elliptical_rounded_box(float px,
                                float py,
                                float hw,
                                float hh,
                                const float rx_in[4],
                                const float ry_in[4]) noexcept {
    /* CSS Backgrounds 3 §4.5 overlap scale factor f = min(w/(rx0+rx1), w/(rx3+rx2), h/(ry0+ry3), h/(ry1+ry2), 1). */
    const float w = 2.0F * hw;
    const float h = 2.0F * hh;
    float f = 1.0F;
    auto check_pair = [&](float a, float b, float lim) noexcept {
        const float sum = a + b;
        if (sum > lim && sum > kAlphaEps) f = std::min(f, lim / sum);
    };
    check_pair(rx_in[0], rx_in[1], w);
    check_pair(rx_in[3], rx_in[2], w);
    check_pair(ry_in[0], ry_in[3], h);
    check_pair(ry_in[1], ry_in[2], h);

    size_t corner = 0U;
    if (px >= 0.0F) corner = (py < 0.0F) ? 1U : 2U;
    else corner = (py < 0.0F) ? 0U : 3U;
    const float rx = std::max(0.0F, rx_in[corner] * f);
    const float ry = std::max(0.0F, ry_in[corner] * f);
    const float ax = std::fabs(px);
    const float ay = std::fabs(py);
    const float dx = ax - (hw - rx);
    const float dy = ay - (hh - ry);
    if (rx <= kAlphaEps || ry <= kAlphaEps) {
        const float qx = ax - hw;
        const float qy = ay - hh;
        return std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F)) + std::min(std::max(qx, qy), 0.0F);
    }
    if (dx > 0.0F && dy > 0.0F) {
        const float norm = std::hypot(dx / rx, dy / ry);
        const float grad = std::max(kAlphaEps, std::hypot(dx / (rx * rx), dy / (ry * ry)));
        return (norm > kAlphaEps) ? ((norm - 1.0F) * norm / grad) : -std::min(rx, ry);
    }
    const float qx = ax - hw;
    const float qy = ay - hh;
    return std::min(std::max(qx, qy), 0.0F) + std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F));
}

float eval_poly_subpaths_aa(float fcx,
                            float fcy,
                            const float* xy,
                            size_t max_points,
                            const uint16_t* sub_ends,
                            uint8_t sub_count,
                            bool evenodd) noexcept {
    constexpr size_t kMinSubpathPoints = 3U;
    int winding = 0;
    float min_d2 = std::numeric_limits<float>::infinity();
    size_t start = 0U;
    for (uint8_t s = 0U; s < sub_count; ++s) {
        const size_t end = std::min<size_t>(static_cast<size_t>(sub_ends[s]), max_points);
        if (end < start || (end - start) < kMinSubpathPoints) {
            start = std::max(start, end);
            continue;
        }
        const size_t cnt = end - start;
        for (size_t k = 0U, prev = cnt - 1U; k < cnt; prev = k++) {
            const size_t i0 = (start + prev) * 2U;
            const size_t i1 = (start + k) * 2U;
            const float x0 = xy[i0 + 0U];
            const float y0 = xy[i0 + 1U];
            const float x1 = xy[i1 + 0U];
            const float y1 = xy[i1 + 1U];
            if (y0 <= fcy) {
                if (y1 > fcy && ((x1 - x0) * (fcy - y0) - (fcx - x0) * (y1 - y0)) > 0.0F) {
                    ++winding;
                }
            } else {
                if (y1 <= fcy && ((x1 - x0) * (fcy - y0) - (fcx - x0) * (y1 - y0)) < 0.0F) {
                    --winding;
                }
            }
            const float ex = x1 - x0;
            const float ey = y1 - y0;
            const float len2 = ex * ex + ey * ey;
            const float t = (len2 > kAlphaEps)
                                ? std::clamp(((fcx - x0) * ex + (fcy - y0) * ey) / len2, 0.0F, 1.0F)
                                : 0.0F;
            const float dx = x0 + t * ex - fcx;
            const float dy = y0 + t * ey - fcy;
            min_d2 = std::min(min_d2, dx * dx + dy * dy);
        }
        start = end;
    }
    if (!std::isfinite(min_d2)) return 0.0F;
    const bool inside = evenodd ? ((winding & 1) != 0) : (winding != 0);
    const float sd = inside ? -std::sqrt(min_d2) : std::sqrt(min_d2);
    return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
}

/* CSS Masking 1 §5.1 / CSS Shapes 1 & 2: half-border-box reference inset slots in poly_xy[10..14]. */
constexpr size_t kClipHbTopIdx = 10U;
constexpr size_t kClipHbRightIdx = 11U;
constexpr size_t kClipHbBottomIdx = 12U;
constexpr size_t kClipHbLeftIdx = 13U;
constexpr size_t kClipHbFlagIdx = 14U;
constexpr float kClipHalfBorderBoxFlagThresh = 0.5F;

/* Separable premultiplied-alpha high-quality image resampler constants (Lanczos-3 / Mitchell-Netravali). */
constexpr uint64_t kMaxResampledImagePixels = 16ULL * 1024ULL * 1024ULL;
constexpr uint32_t kResampleMinHqAutoDim = 2U * static_cast<uint32_t>(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A);
constexpr float kResampleMitchellRadius = 2.0F;
constexpr float kResampleBilinearRadius = 1.0F;
constexpr float kResampleExactIntScaleEps = 1.0e-3F;
constexpr double kGradInfFiniteProxyD = 1.0e11; /* 53-bit double preserves <2e-5 px ULP at 1e11 px */
constexpr double kGradDoubleHalf = 0.5;
constexpr double kGradPercentDivisorD = 100.0;
constexpr double kGradSqrt2D = 1.4142135623730950488;
constexpr double kGradAlphaEpsD = 1.0e-9;

float resample_kernel_weight(float x, GravityImageResampleFilter filt) noexcept {
    constexpr double kPiD = 3.14159265358979323846;
    const float ax = std::fabs(x);
    if (filt == GRAVITY_IMAGE_RESAMPLE_LANCZOS3) {
        const float a = static_cast<float>(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A);
        if (ax >= a) return 0.0F;
        if (ax < kAlphaEps) return 1.0F;
        const double px = kPiD * static_cast<double>(ax);
        const double pxa = px / static_cast<double>(a);
        return static_cast<float>((std::sin(px) / px) * (std::sin(pxa) / pxa));
    }
    if (filt == GRAVITY_IMAGE_RESAMPLE_MITCHELL) {
        /* Mitchell-Netravali (1988) piecewise cubic reconstruction kernel parameterized by (B, C). */
        constexpr float kB = static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_B_NUM) /
                             static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_B_DEN);
        constexpr float kC = static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_C_NUM) /
                             static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_C_DEN);
        constexpr float kMitchellDiv = 6.0F;
        constexpr float kMitchellP3 = (12.0F - 9.0F * kB - 6.0F * kC) / kMitchellDiv;
        constexpr float kMitchellP2 = (-18.0F + 12.0F * kB + 6.0F * kC) / kMitchellDiv;
        constexpr float kMitchellP0 = (6.0F - 2.0F * kB) / kMitchellDiv;
        constexpr float kMitchellQ3 = (-kB - 6.0F * kC) / kMitchellDiv;
        constexpr float kMitchellQ2 = (6.0F * kB + 30.0F * kC) / kMitchellDiv;
        constexpr float kMitchellQ1 = (-12.0F * kB - 48.0F * kC) / kMitchellDiv;
        constexpr float kMitchellQ0 = (8.0F * kB + 24.0F * kC) / kMitchellDiv;
        if (ax < 1.0F) {
            return (kMitchellP3 * ax + kMitchellP2) * ax * ax + kMitchellP0;
        }
        if (ax < kResampleMitchellRadius) {
            return ((kMitchellQ3 * ax + kMitchellQ2) * ax + kMitchellQ1) * ax + kMitchellQ0;
        }
        return 0.0F;
    }
    return (ax < 1.0F) ? (1.0F - ax) : 0.0F;
}

float resample_kernel_radius(GravityImageResampleFilter filt) noexcept {
    if (filt == GRAVITY_IMAGE_RESAMPLE_LANCZOS3) {
        return static_cast<float>(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A);
    }
    if (filt == GRAVITY_IMAGE_RESAMPLE_MITCHELL) return kResampleMitchellRadius;
    return kResampleBilinearRadius;
}

bool resample_rgba_hq(const uint8_t* src,
                      uint32_t sw,
                      uint32_t sh,
                      uint32_t dw,
                      uint32_t dh,
                      GravityImageResampleFilter filter,
                      std::vector<uint8_t>& out_rgba) {
    if (src == nullptr || sw == 0U || sh == 0U || dw == 0U || dh == 0U) return false;
    if (static_cast<uint64_t>(dw) * static_cast<uint64_t>(dh) > kMaxResampledImagePixels) return false;
    size_t src_px = 0U, src_bytes = 0U, dst_px = 0U, dst_bytes = 0U, tmp_px = 0U, tmp_elems = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(sw), static_cast<size_t>(sh), &src_px) ||
        !gravity_checked_mul_size(src_px, kRgbaBytesPerPixel, &src_bytes) ||
        !gravity_checked_mul_size(static_cast<size_t>(dw), static_cast<size_t>(dh), &dst_px) ||
        !gravity_checked_mul_size(dst_px, kRgbaBytesPerPixel, &dst_bytes) ||
        !gravity_checked_mul_size(static_cast<size_t>(sh), static_cast<size_t>(dw), &tmp_px) ||
        !gravity_checked_mul_size(tmp_px, kRgbaBytesPerPixel, &tmp_elems)) {
        return false;
    }
    if (sw == dw && sh == dh) {
        out_rgba.assign(src, src + src_bytes);
        return true;
    }
    auto resolve_axis = [&](uint32_t in_n, uint32_t out_n) noexcept -> GravityImageResampleFilter {
        if (filter != GRAVITY_IMAGE_RESAMPLE_AUTO) return filter;
        return (out_n < in_n) ? GRAVITY_IMAGE_RESAMPLE_LANCZOS3 : GRAVITY_IMAGE_RESAMPLE_MITCHELL;
    };
    const GravityImageResampleFilter fx = resolve_axis(sw, dw);
    const GravityImageResampleFilter fy = resolve_axis(sh, dh);
    constexpr float kInv255 = 1.0F / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr float kChannelMax = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr long kChanMaxL = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);

    struct TapSpan {
        uint32_t start = 0U;
        uint32_t count = 0U;
        size_t w_off = 0U;
    };
    auto build_taps = [](uint32_t in_n, uint32_t out_n, GravityImageResampleFilter flt,
                         std::vector<TapSpan>& spans, std::vector<float>& weights) {
        spans.resize(out_n);
        weights.clear();
        const float ratio = static_cast<float>(in_n) / static_cast<float>(out_n);
        const float scale = (ratio > 1.0F) ? ratio : 1.0F;
        const float radius = resample_kernel_radius(flt) * scale;
        const float inv_scale = 1.0F / scale;
        weights.reserve(static_cast<size_t>(out_n) *
                        static_cast<size_t>(std::ceil(radius * 2.0F) + 2.0F));
        for (uint32_t o = 0U; o < out_n; ++o) {
            const float center = (static_cast<float>(o) + kHalf) * ratio - kHalf;
            const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(std::floor(center - radius)));
            const int32_t right = std::min<int32_t>(
                static_cast<int32_t>(in_n) - 1, static_cast<int32_t>(std::ceil(center + radius)));
            const size_t off = weights.size();
            float wsum = 0.0F;
            for (int32_t s = left; s <= right; ++s) {
                const float w = resample_kernel_weight((static_cast<float>(s) - center) * inv_scale, flt);
                weights.push_back(w);
                wsum += w;
            }
            const uint32_t cnt = static_cast<uint32_t>(right - left + 1);
            if (std::fabs(wsum) > kAlphaEps) {
                const float inv_sum = 1.0F / wsum;
                for (uint32_t k = 0U; k < cnt; ++k) weights[off + k] *= inv_sum;
            } else if (cnt > 0U) {
                weights[off] = 1.0F;
            }
            spans[o] = TapSpan{static_cast<uint32_t>(left), cnt, off};
        }
    };

    std::vector<TapSpan> x_spans, y_spans;
    std::vector<float> x_w, y_w;
    build_taps(sw, dw, fx, x_spans, x_w);
    build_taps(sh, dh, fy, y_spans, y_w);

    std::vector<float> tmp(tmp_elems, 0.0F);
    for (uint32_t y = 0U; y < sh; ++y) {
        const uint8_t* srow = src + static_cast<size_t>(y) * sw * kRgbaBytesPerPixel;
        float* drow = tmp.data() + static_cast<size_t>(y) * dw * kRgbaBytesPerPixel;
        for (uint32_t x = 0U; x < dw; ++x) {
            const TapSpan& sp = x_spans[x];
            float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
            for (uint32_t k = 0U; k < sp.count; ++k) {
                const float w = x_w[sp.w_off + k];
                const uint8_t* p = srow + static_cast<size_t>(sp.start + k) * kRgbaBytesPerPixel;
                const float pa = static_cast<float>(p[3]) * kInv255;
                r += (static_cast<float>(p[0]) * kInv255 * pa) * w;
                g += (static_cast<float>(p[1]) * kInv255 * pa) * w;
                b += (static_cast<float>(p[2]) * kInv255 * pa) * w;
                a += pa * w;
            }
            float* dst = drow + static_cast<size_t>(x) * kRgbaBytesPerPixel;
            dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a;
        }
    }

    out_rgba.resize(dst_bytes);
    for (uint32_t y = 0U; y < dh; ++y) {
        const TapSpan& sp = y_spans[y];
        uint8_t* drow = out_rgba.data() + static_cast<size_t>(y) * dw * kRgbaBytesPerPixel;
        for (uint32_t x = 0U; x < dw; ++x) {
            float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
            for (uint32_t k = 0U; k < sp.count; ++k) {
                const float w = y_w[sp.w_off + k];
                const float* p = tmp.data() +
                                 (static_cast<size_t>(sp.start + k) * dw + x) * kRgbaBytesPerPixel;
                r += p[0] * w;
                g += p[1] * w;
                b += p[2] * w;
                a += p[3] * w;
            }
            const float ac = std::clamp(a, 0.0F, 1.0F);
            float ur = 0.0F, ug = 0.0F, ub = 0.0F;
            if (ac > kAlphaEps) {
                const float inv_a = 1.0F / ac;
                ur = std::clamp(r * inv_a, 0.0F, 1.0F);
                ug = std::clamp(g * inv_a, 0.0F, 1.0F);
                ub = std::clamp(b * inv_a, 0.0F, 1.0F);
            }
            uint8_t* dp = drow + static_cast<size_t>(x) * kRgbaBytesPerPixel;
            dp[0] = static_cast<uint8_t>(std::clamp(std::lround(ur * kChannelMax), 0L, kChanMaxL));
            dp[1] = static_cast<uint8_t>(std::clamp(std::lround(ug * kChannelMax), 0L, kChanMaxL));
            dp[2] = static_cast<uint8_t>(std::clamp(std::lround(ub * kChannelMax), 0L, kChanMaxL));
            dp[3] = static_cast<uint8_t>(std::clamp(std::lround(ac * kChannelMax), 0L, kChanMaxL));
        }
    }
    return true;
}

float clip_path_aa_coverage(float fcx,
                              float fcy,
                              const GravityRect& r_in,
                              const GravityCssCornerRadii& ref_radii,
                              const GravityCssClipPath& cp) noexcept {
    if (cp.kind == GRAVITY_CLIP_PATH_NONE) return 1.0F;
    GravityRect r = r_in;
    if (cp.kind == GRAVITY_CLIP_PATH_BOX_ONLY) {
        if (r.width <= 0.0F || r.height <= 0.0F) return 0.0F;
        const bool has_r = (ref_radii.top_left > 0.0F || ref_radii.top_right > 0.0F ||
                            ref_radii.bottom_right > 0.0F || ref_radii.bottom_left > 0.0F);
        return pixel_box_coverage(fcx, fcy, r, ref_radii, has_r);
    }
    auto resolve_dim = [](float v, float basis) noexcept -> float {
        return v < 0.0F ? -v : (v * basis);
    };
    if (cp.kind == GRAVITY_CLIP_PATH_CIRCLE) {
        float cx = 0.0F, cy = 0.0F, rad = 0.0F;
        if (cp.point_count == kClipExtParamsTag) {
            if (cp.poly_xy[kClipHbFlagIdx] > kClipHalfBorderBoxFlagThresh) {
                const float ht = cp.poly_xy[kClipHbTopIdx];
                const float hr = cp.poly_xy[kClipHbRightIdx];
                const float hb = cp.poly_xy[kClipHbBottomIdx];
                const float hl = cp.poly_xy[kClipHbLeftIdx];
                r = GravityRect{r.x + hl, r.y + ht, std::max(0.0F, r.width - hl - hr), std::max(0.0F, r.height - ht - hb)};
            }
            cx = r.x + cp.poly_xy[0] * r.width + cp.poly_xy[1];
            cy = r.y + cp.poly_xy[2] * r.height + cp.poly_xy[3];
            const float mode = cp.poly_xy[4];
            const float dx0 = std::fabs(cx - r.x);
            const float dx1 = std::fabs((r.x + r.width) - cx);
            const float dy0 = std::fabs(cy - r.y);
            const float dy1 = std::fabs((r.y + r.height) - cy);
            if (mode == kClipRadModeClosestSide) {
                rad = std::min({dx0, dx1, dy0, dy1});
            } else if (mode == kClipRadModeFarthestSide) {
                rad = std::max({dx0, dx1, dy0, dy1});
            } else if (mode == kClipRadModeClosestCorner) {
                rad = std::min({std::hypot(dx0, dy0), std::hypot(dx1, dy0),
                                std::hypot(dx0, dy1), std::hypot(dx1, dy1)});
            } else if (mode == kClipRadModeFarthestCorner) {
                rad = std::max({std::hypot(dx0, dy0), std::hypot(dx1, dy0),
                                std::hypot(dx0, dy1), std::hypot(dx1, dy1)});
            } else {
                const float diag = std::hypot(r.width, r.height) / kSqrt2Float;
                rad = std::max(0.0F, cp.poly_xy[5] * diag + cp.poly_xy[6]);
            }
        } else {
            if (r.width <= 0.0F || r.height <= 0.0F) return 0.0F;
            cx = r.x + cp.params[0] * r.width;
            cy = r.y + cp.params[1] * r.height;
            const float diag = std::hypot(r.width, r.height) / kSqrt2Float;
            rad = resolve_dim(cp.params[2], diag);
        }
        if (rad <= kAlphaEps) return 0.0F;
        const float sd = std::hypot(fcx - cx, fcy - cy) - rad;
        return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_ELLIPSE) {
        float cx = 0.0F, cy = 0.0F, rx = 0.0F, ry = 0.0F;
        if (cp.point_count == kClipExtParamsTag) {
            if (cp.poly_xy[kClipHbFlagIdx] > kClipHalfBorderBoxFlagThresh) {
                const float ht = cp.poly_xy[kClipHbTopIdx];
                const float hr = cp.poly_xy[kClipHbRightIdx];
                const float hb = cp.poly_xy[kClipHbBottomIdx];
                const float hl = cp.poly_xy[kClipHbLeftIdx];
                r = GravityRect{r.x + hl, r.y + ht, std::max(0.0F, r.width - hl - hr), std::max(0.0F, r.height - ht - hb)};
            }
            cx = r.x + cp.poly_xy[0] * r.width + cp.poly_xy[1];
            cy = r.y + cp.poly_xy[2] * r.height + cp.poly_xy[3];
            const float dx0 = std::fabs(cx - r.x);
            const float dx1 = std::fabs((r.x + r.width) - cx);
            const float dy0 = std::fabs(cy - r.y);
            const float dy1 = std::fabs((r.y + r.height) - cy);
            /* CSS Shapes 1 §3.1: closest-corner / farthest-corner <shape-radius> is Euclidean
               distance from center to the nearest/farthest corner of the reference box. */
            auto resolve_er = [](float mode, float pct, float px, float basis,
                                 float d0, float d1, float o0, float o1) noexcept -> float {
                if (mode == kClipRadModeClosestSide) return std::min(d0, d1);
                if (mode == kClipRadModeFarthestSide) return std::max(d0, d1);
                if (mode == kClipRadModeClosestCorner) {
                    return std::hypot(std::min(d0, d1), std::min(o0, o1));
                }
                if (mode == kClipRadModeFarthestCorner) {
                    return std::hypot(std::max(d0, d1), std::max(o0, o1));
                }
                return std::max(0.0F, pct * basis + px);
            };
            rx = resolve_er(cp.poly_xy[4], cp.poly_xy[5], cp.poly_xy[6], r.width, dx0, dx1, dy0, dy1);
            ry = resolve_er(cp.poly_xy[7], cp.poly_xy[8], cp.poly_xy[9], r.height, dy0, dy1, dx0, dx1);
        } else {
            if (r.width <= 0.0F || r.height <= 0.0F) return 0.0F;
            cx = r.x + cp.params[0] * r.width;
            cy = r.y + cp.params[1] * r.height;
            rx = resolve_dim(cp.params[2], r.width);
            ry = resolve_dim(cp.params[3], r.height);
        }
        if (rx <= kAlphaEps || ry <= kAlphaEps) return 0.0F;
        const float dx = fcx - cx;
        const float dy = fcy - cy;
        const float norm = std::hypot(dx / rx, dy / ry);
        const float grad = std::max(kAlphaEps, std::hypot(dx / (rx * rx), dy / (ry * ry)));
        const float sd = (norm > kAlphaEps) ? ((norm - 1.0F) * norm / grad) : -std::min(rx, ry);
        return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_INSET) {
        if (cp.point_count == kClipExtParamsTag) {
            const float top = cp.poly_xy[0] * r.height + cp.poly_xy[1];
            const float right = cp.poly_xy[2] * r.width + cp.poly_xy[3];
            const float bottom = cp.poly_xy[4] * r.height + cp.poly_xy[5];
            const float left = cp.poly_xy[6] * r.width + cp.poly_xy[7];
            const GravityRect inner{r.x + left, r.y + top, r.width - left - right, r.height - top - bottom};
            if (inner.width <= 0.0F || inner.height <= 0.0F) return 0.0F;
            if (cp.poly_xy[24] <= 0.0F) {
                return pixel_box_coverage(fcx, fcy, inner, GravityCssCornerRadii{}, false);
            }
            /* CSS Shapes 1 §3.1: percentage round radii resolve against reference box r, not inner rect. */
            float rx[4]{}, ry[4]{};
            for (size_t c = 0U; c < 4U; ++c) {
                rx[c] = std::max(0.0F, cp.poly_xy[8U + c * 2U + 0U] * r.width + cp.poly_xy[8U + c * 2U + 1U]);
                ry[c] = std::max(0.0F, cp.poly_xy[16U + c * 2U + 0U] * r.height + cp.poly_xy[16U + c * 2U + 1U]);
            }
            const float hw = inner.width * kHalf;
            const float hh = inner.height * kHalf;
            const float sd = sd_elliptical_rounded_box(fcx - (inner.x + hw), fcy - (inner.y + hh), hw, hh, rx, ry);
            return std::clamp(kAaWidth - sd, 0.0F, 1.0F);
        }
        const float top = resolve_dim(cp.params[0], r.height);
        const float right = resolve_dim(cp.params[1], r.width);
        const float bottom = resolve_dim(cp.params[2], r.height);
        const float left = resolve_dim(cp.params[3], r.width);
        const GravityRect inner{r.x + left, r.y + top, std::max(0.0F, r.width - left - right),
                                std::max(0.0F, r.height - top - bottom)};
        if (inner.width <= 0.0F || inner.height <= 0.0F) return 0.0F;
        const bool has_per_corner = (cp.inset_radii[0] > 0.0F || cp.inset_radii[1] > 0.0F ||
                                     cp.inset_radii[2] > 0.0F || cp.inset_radii[3] > 0.0F);
        const float safe_r = std::max(0.0F, cp.inset_radius);
        const GravityCssCornerRadii rad =
            has_per_corner
                ? GravityCssCornerRadii{cp.inset_radii[0], cp.inset_radii[1], cp.inset_radii[2], cp.inset_radii[3]}
                : GravityCssCornerRadii{safe_r, safe_r, safe_r, safe_r};
        return pixel_box_coverage(fcx, fcy, inner, rad, has_per_corner || safe_r > 0.0F);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_POLYGON && cp.point_count >= 3U) {
        const size_t n = std::min<size_t>(cp.point_count, static_cast<size_t>(GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS) / 2U);
        float tmp_xy[GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS]{};
        const bool use_ext_poly = (cp.path_point_count == cp.point_count);
        for (size_t i = 0U; i < n; ++i) {
            if (use_ext_poly) {
                tmp_xy[i * 2U + 0U] = r.x + cp.path_xy[i * 4U + 0U] * r.width + cp.path_xy[i * 4U + 1U];
                tmp_xy[i * 2U + 1U] = r.y + cp.path_xy[i * 4U + 2U] * r.height + cp.path_xy[i * 4U + 3U];
            } else {
                tmp_xy[i * 2U + 0U] = r.x + resolve_dim(cp.poly_xy[i * 2U + 0U], r.width);
                tmp_xy[i * 2U + 1U] = r.y + resolve_dim(cp.poly_xy[i * 2U + 1U], r.height);
            }
        }
        const uint16_t sub_end = static_cast<uint16_t>(n);
        return eval_poly_subpaths_aa(fcx, fcy, tmp_xy, n, &sub_end, 1U, cp.evenodd);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_PATH) {
        if (cp.point_count == kClipPathEmptyTag) return 0.0F;
        if (cp.path_point_count >= 3U && cp.path_subpath_count > 0U) {
            const size_t n = std::min<size_t>(cp.path_point_count, static_cast<size_t>(GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS));
            const bool is_obb = (cp.point_count == kClipPathObjectBBoxTag);
            const bool has_obb_xf = is_obb && (cp.inset_radius > 0.0F);
            const float sx = is_obb ? r.width : 1.0F;
            const float sy = is_obb ? r.height : 1.0F;
            float tmp_xy[GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS * 2U]{};
            for (size_t i = 0U; i < n; ++i) {
                const float lx = cp.path_xy[i * 2U + 0U] * sx;
                const float ly = cp.path_xy[i * 2U + 1U] * sy;
                if (has_obb_xf) {
                    tmp_xy[i * 2U + 0U] = r.x + cp.params[0] * lx + cp.params[2] * ly + cp.inset_radii[0];
                    tmp_xy[i * 2U + 1U] = r.y + cp.params[1] * lx + cp.params[3] * ly + cp.inset_radii[1];
                } else {
                    tmp_xy[i * 2U + 0U] = r.x + lx;
                    tmp_xy[i * 2U + 1U] = r.y + ly;
                }
            }
            const uint8_t sc = std::min<uint8_t>(cp.path_subpath_count, static_cast<uint8_t>(GRAVITY_CSS_CLIP_PATH_MAX_SUBPATHS));
            return eval_poly_subpaths_aa(fcx, fcy, tmp_xy, n, cp.path_subpath_ends, sc, cp.evenodd);
        }
        return 0.0F;
    }
    return 1.0F;
}

float eval_clip_mask(float fcx, float fcy, const ClipMaskView* mask) noexcept {
    if (mask == nullptr || mask->empty()) return 1.0F;
    float cov = 1.0F;
    for (size_t i = 0U; i < mask->count; ++i) {
        const ClipShape& cs = mask->shapes[mask->indices[i]];
        if (cs.is_clip_path) {
            cov *= clip_path_aa_coverage(fcx, fcy, cs.rect, cs.radii, cs.clip_path);
        } else if (cs.is_border_area) {
            /* CSS Backgrounds 4 §2.2: background-clip: border-area masks to border ring. */
            const bool any_vis =
                (cs.border_widths.top > 0.0F && cs.border_styles[0] != GRAVITY_BORDER_NONE && cs.border_styles[0] != GRAVITY_BORDER_HIDDEN) ||
                (cs.border_widths.right > 0.0F && cs.border_styles[1] != GRAVITY_BORDER_NONE && cs.border_styles[1] != GRAVITY_BORDER_HIDDEN) ||
                (cs.border_widths.bottom > 0.0F && cs.border_styles[2] != GRAVITY_BORDER_NONE && cs.border_styles[2] != GRAVITY_BORDER_HIDDEN) ||
                (cs.border_widths.left > 0.0F && cs.border_styles[3] != GRAVITY_BORDER_NONE && cs.border_styles[3] != GRAVITY_BORDER_HIDDEN);
            if (!any_vis) return 0.0F;
            const bool has_or = (cs.radii.top_left > 0.0F || cs.radii.top_right > 0.0F ||
                                 cs.radii.bottom_right > 0.0F || cs.radii.bottom_left > 0.0F);
            const float out_cov = pixel_box_coverage(fcx, fcy, cs.rect, cs.radii, has_or);
            if (out_cov <= kAlphaEps) return 0.0F;
            const GravityRect in_r{
                cs.rect.x + cs.border_widths.left,
                cs.rect.y + cs.border_widths.top,
                std::max(0.0F, cs.rect.width - cs.border_widths.left - cs.border_widths.right),
                std::max(0.0F, cs.rect.height - cs.border_widths.top - cs.border_widths.bottom)};
            const GravityCssCornerRadii in_rad{
                std::max(0.0F, cs.radii.top_left - std::max(cs.border_widths.left, cs.border_widths.top)),
                std::max(0.0F, cs.radii.top_right - std::max(cs.border_widths.right, cs.border_widths.top)),
                std::max(0.0F, cs.radii.bottom_right - std::max(cs.border_widths.right, cs.border_widths.bottom)),
                std::max(0.0F, cs.radii.bottom_left - std::max(cs.border_widths.left, cs.border_widths.bottom))};
            const bool has_ir = (in_rad.top_left > 0.0F || in_rad.top_right > 0.0F ||
                                 in_rad.bottom_right > 0.0F || in_rad.bottom_left > 0.0F);
            const float in_cov = (in_r.width > 0.0F && in_r.height > 0.0F)
                                     ? pixel_box_coverage(fcx, fcy, in_r, in_rad, has_ir)
                                     : 0.0F;
            float ring = std::max(0.0F, out_cov - in_cov);
            /* Support border-style: double, dashed, dotted cutouts for border-area clip. */
            if (ring > kAlphaEps) {
                const float r_cx = cs.rect.x + cs.rect.width * kHalf;
                const float r_cy = cs.rect.y + cs.rect.height * kHalf;
                const float ndx = (fcx - r_cx) / std::max(1.0F, cs.rect.width * kHalf);
                const float ndy = (fcy - r_cy) / std::max(1.0F, cs.rect.height * kHalf);
                size_t side = 0U;
                if (std::fabs(ndy) >= std::fabs(ndx)) {
                    side = (ndy < 0.0F) ? 0U : 2U;
                } else {
                    side = (ndx > 0.0F) ? 1U : 3U;
                }
                const GravityCssBorderStyle bst = cs.border_styles[side];
                const float bwidths[4]{cs.border_widths.top, cs.border_widths.right,
                                       cs.border_widths.bottom, cs.border_widths.left};
                const float sbw = bwidths[side];
                if (bst == GRAVITY_BORDER_NONE || bst == GRAVITY_BORDER_HIDDEN || sbw <= 0.0F) {
                    ring = 0.0F;
                } else if (bst == GRAVITY_BORDER_DOUBLE) {
                    const GravityRect mid_out{
                        cs.rect.x + cs.border_widths.left * kDoubleThird,
                        cs.rect.y + cs.border_widths.top * kDoubleThird,
                        std::max(0.0F, cs.rect.width - (cs.border_widths.left + cs.border_widths.right) * kDoubleThird),
                        std::max(0.0F, cs.rect.height - (cs.border_widths.top + cs.border_widths.bottom) * kDoubleThird)};
                    const GravityRect mid_in{
                        cs.rect.x + cs.border_widths.left * (2.0F * kDoubleThird),
                        cs.rect.y + cs.border_widths.top * (2.0F * kDoubleThird),
                        std::max(0.0F, cs.rect.width - (cs.border_widths.left + cs.border_widths.right) * (2.0F * kDoubleThird)),
                        std::max(0.0F, cs.rect.height - (cs.border_widths.top + cs.border_widths.bottom) * (2.0F * kDoubleThird))};
                    if (mid_out.width > 0.0F && mid_out.height > 0.0F) {
                        const float mo = pixel_box_coverage(fcx, fcy, mid_out, GravityCssCornerRadii{}, false);
                        const float mi = (mid_in.width > 0.0F && mid_in.height > 0.0F)
                                             ? pixel_box_coverage(fcx, fcy, mid_in, GravityCssCornerRadii{}, false)
                                             : 0.0F;
                        ring = std::max(0.0F, ring - std::max(0.0F, mo - mi));
                    }
                } else if (bst == GRAVITY_BORDER_DASHED || bst == GRAVITY_BORDER_DOTTED) {
                    const bool horiz_side = (side == 0U || side == 2U);
                    const float period = std::max(
                        2.0F, sbw * (bst == GRAVITY_BORDER_DASHED ? kDashPeriodMult : kDotPeriodMult));
                    const float on_len = (bst == GRAVITY_BORDER_DASHED) ? (sbw * kDashDutyMult) : sbw;
                    const float along = horiz_side ? (fcx - cs.rect.x) : (fcy - cs.rect.y);
                    const float mod_p = std::fmod(std::max(0.0F, along), period);
                    if (mod_p >= on_len) ring = 0.0F;
                }
            }
            cov *= ring;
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

    /* CSS Backgrounds 3 §7.1.1 & CSSWG #7103: corner radius adjustment under spread expansion. */
    auto adjust_spread_radius = [](float r, float expand_sp, float half_min_dim) noexcept -> float {
        if (expand_sp <= 0.0F) return std::max(0.0F, r + expand_sp);
        if (r <= kAlphaEps) return 0.0F;
        if (r >= expand_sp || (half_min_dim > kAlphaEps && r >= half_min_dim - kAlphaEps)) {
            return r + expand_sp;
        }
        const float ratio_m1 = (r / expand_sp) - 1.0F;
        return std::max(0.0F, r + expand_sp * (1.0F + ratio_m1 * ratio_m1 * ratio_m1));
    };
    const float box_half_min = std::min(cmd.rect.width, cmd.rect.height) * kHalf;
    const bool is_sharp_shadow = (sh.blur_px <= kAlphaEps);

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
        const GravityRect inner_rect{
            inner_cx - inner_w * kHalf, inner_cy - inner_h * kHalf, inner_w, inner_h};
        const GravityCssCornerRadii inner_r{
            adjust_spread_radius(cmd.radii.top_left, -sh.spread_px, box_half_min),
            adjust_spread_radius(cmd.radii.top_right, -sh.spread_px, box_half_min),
            adjust_spread_radius(cmd.radii.bottom_right, -sh.spread_px, box_half_min),
            adjust_spread_radius(cmd.radii.bottom_left, -sh.spread_px, box_half_min)};
        const bool has_inner_r = (inner_r.top_left > 0.0F || inner_r.top_right > 0.0F ||
                                  inner_r.bottom_right > 0.0F || inner_r.bottom_left > 0.0F);
        for (int py = iy0; py < iy1; ++py) {
            const float fcy = static_cast<float>(py) + kHalf;
            for (int px = ix0; px < ix1; ++px) {
                const float fcx = static_cast<float>(px) + kHalf;
                const float box_cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius);
                if (box_cov <= kAlphaEps) continue;
                float shadow_cov = 1.0F;
                if (inner_w > 0.0F && inner_h > 0.0F) {
                    if (is_sharp_shadow) {
                        shadow_cov = 1.0F - pixel_box_coverage(fcx, fcy, inner_rect, inner_r, has_inner_r);
                    } else {
                        const float sd_in = sd_rounded_box(
                            fcx - inner_cx, fcy - inner_cy, inner_w * kHalf, inner_h * kHalf, inner_r);
                        const float t = std::clamp((sd_in + half_blur) / (2.0F * half_blur), 0.0F, 1.0F);
                        shadow_cov = t * t * (kSmoothstepC1 - kSmoothstepC2 * t);
                    }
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

    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
    const GravityCssCornerRadii shadow_radii{
        adjust_spread_radius(cmd.radii.top_left, sh.spread_px, box_half_min),
        adjust_spread_radius(cmd.radii.top_right, sh.spread_px, box_half_min),
        adjust_spread_radius(cmd.radii.bottom_right, sh.spread_px, box_half_min),
        adjust_spread_radius(cmd.radii.bottom_left, sh.spread_px, box_half_min)};
    const bool has_shadow_radius =
        (shadow_radii.top_left > 0.0F || shadow_radii.top_right > 0.0F ||
         shadow_radii.bottom_right > 0.0F || shadow_radii.bottom_left > 0.0F);

    int in_x0 = ix1, in_y0 = iy1, in_x1 = ix1, in_y1 = iy1;
    if (!has_clip_mask) {
        const float r_max = std::min(
            std::max({shadow_radii.top_left, shadow_radii.top_right, shadow_radii.bottom_right,
                      shadow_radii.bottom_left}),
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
        float sh_cov = 0.0F;
        if (is_sharp_shadow) {
            sh_cov = pixel_box_coverage(fcx, fcy, shadow_rect, shadow_radii, has_shadow_radius);
        } else {
            const float sd = sd_rounded_box(fcx - cx, fcy - cy, hw, hh, shadow_radii);
            const float t = std::clamp((half_blur - sd) / (2.0F * half_blur), 0.0F, 1.0F);
            sh_cov = t * t * (kSmoothstepC1 - kSmoothstepC2 * t);
        }
        const float smooth_cov = sh_cov * cutout_cov * eval_clip_mask(fcx, fcy, clip_mask);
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

/* CSS Color 4 §12 / §13.2 / §17: Self-contained double-precision color space conversion,
   polar hue interpolation, premultiplied alpha blending, and OKLCH binary-search sRGB gamut mapping. */
namespace grad_color4 {

constexpr double kPiD = 3.14159265358979323846;
constexpr double kHalfTurnDeg = 180.0;
constexpr double kFullTurnDeg = 360.0;
constexpr double kDegToRad = kPiD / kHalfTurnDeg;
constexpr double kRadToDeg = kHalfTurnDeg / kPiD;
constexpr double kPctScale = static_cast<double>(GRAVITY_CSS_PERCENT_FULL);
constexpr double kChMax = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
constexpr double kSrgbLinThresh =
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_GAMMA_THRESH_NUM) /
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_GAMMA_THRESH_DEN);
constexpr double kSrgbGamThresh = 0.0031308;
constexpr double kSrgbSlope =
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_LINEAR_SLOPE_NUM) /
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_LINEAR_SLOPE_DEN);
constexpr double kSrgbOff =
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_OFFSET_NUM) /
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_OFFSET_DEN);
constexpr double kSrgbGamma =
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_GAMMA_EXP_NUM) /
    static_cast<double>(GRAVITY_CSS_COLOR_SRGB_GAMMA_EXP_DEN);
constexpr double kA98Gamma = 563.0 / 256.0;
constexpr double kProPhotoLinThresh = 16.0 / 512.0;
constexpr double kProPhotoGamThresh = 1.0 / 512.0;
constexpr double kProPhotoSlope = 16.0;
constexpr double kProPhotoGamma = 1.8;
constexpr double kRec2020Gamma = 2.4;
constexpr double kLabKappa = 24389.0 / 27.0;
constexpr double kLabEps = 216.0 / 24389.0;
constexpr double kLabWx = 0.3457 / 0.3585;
constexpr double kLabWy = 1.0;
constexpr double kLabWz = (1.0 - 0.3457 - 0.3585) / 0.3585;
constexpr double kAchEps = 1.0e-7;
constexpr double kAlphaPremulEps = 1.0e-6;
constexpr double kRoundHalfUpEps = 1.0e-12;
constexpr double kLchAchEps = 0.0015;
constexpr double kOklchAchEps = 0.000004;
/* CSS Color 4 §7/§8/§9: HSL/HWB sextant & CIE Lab transfer constants. */
constexpr double kHueSectorDeg = 60.0;
constexpr double kHueSectorHalfDeg = 30.0;
constexpr double kHueSectorWrap = 12.0;
constexpr double kHueSextantGreenOff = 2.0;
constexpr double kHueSextantBlueOff = 4.0;
constexpr double kHueSextantRedWrap = 6.0;
constexpr double kHslFRedOff = 0.0;
constexpr double kHslFGreenOff = 8.0;
constexpr double kHslFBlueOff = 4.0;
constexpr double kHslRampLow = 3.0;
constexpr double kHslRampHigh = 9.0;
constexpr double kHwbMidLightnessPct = 50.0;
constexpr double kLabOffset = 16.0;
constexpr double kLabLScale = 116.0;
constexpr double kLabAScale = 500.0;
constexpr double kLabBScale = 200.0;

struct Mat3D { double m[3][3]; };

inline std::array<double, 3> mul3(const Mat3D& M, const std::array<double, 3>& v) noexcept {
    return {M.m[0][0] * v[0] + M.m[0][1] * v[1] + M.m[0][2] * v[2],
            M.m[1][0] * v[0] + M.m[1][1] * v[1] + M.m[1][2] * v[2],
            M.m[2][0] * v[0] + M.m[2][1] * v[1] + M.m[2][2] * v[2]};
}

constexpr Mat3D kLinSrgbToXyzD65 = {{{0.4123907992659595, 0.3575843393838780, 0.1804807884018343},
                                     {0.2126390058715103, 0.7151686787677560, 0.0721923153607337},
                                     {0.0193308187155918, 0.1191947797946260, 0.9505321522496607}}};
constexpr Mat3D kXyzD65ToLinSrgb = {{{ 3.2409699419045213, -1.5373831775700935, -0.4986107602930033},
                                     {-0.9692436362808798,  1.8759675015077206,  0.0415550574071756},
                                     { 0.0556300796969936, -0.2039769588889765,  1.0569715142428786}}};
constexpr Mat3D kLinP3ToXyzD65   = {{{0.4865709486482162, 0.2656676931690931, 0.1982172852343625},
                                     {0.2289745640697488, 0.6917385218365064, 0.0792869140937450},
                                     {0.0000000000000000, 0.0451133818589026, 1.0439443689009760}}};
constexpr Mat3D kXyzD65ToLinP3   = {{{ 2.4934969119414250, -0.9313836179191239, -0.4027107844507168},
                                     {-0.8294889695615747,  1.7626640603183463,  0.0236246858419436},
                                     { 0.0358458302437845, -0.0761723892680418,  0.9568845240076872}}};
constexpr Mat3D kLinA98ToXyzD65  = {{{0.5766690429101305, 0.1855582379065463, 0.1882286462349947},
                                     {0.2973449752505360, 0.6273635662554661, 0.0752914584939979},
                                     {0.0270313613864123, 0.0706888525358272, 0.9913375368376388}}};
constexpr Mat3D kXyzD65ToLinA98  = {{{ 2.0415879038107465, -0.5650069742788596, -0.3447313507783296},
                                     {-0.9692436362808798,  1.8759675015077206,  0.0415550574071756},
                                     { 0.0134442806320312, -0.1183623922310184,  1.0151749943912054}}};
constexpr Mat3D kLin2020ToXyzD65 = {{{0.6369580483012914, 0.1446169035862083, 0.1688809751641721},
                                     {0.2627002120112671, 0.6779980715188708, 0.0593017164698619},
                                     {0.0000000000000000, 0.0280726930490874, 1.0609850577107910}}};
constexpr Mat3D kXyzD65ToLin2020 = {{{ 1.7166511879712674, -0.3556707837763923, -0.2533662813736597},
                                     {-0.6666843518324892,  1.6164812366349395,  0.0157685458139111},
                                     { 0.0176398574453108, -0.0427706132578085,  0.9421031212354738}}};
constexpr Mat3D kLinProToXyzD50  = {{{0.7977604896723027, 0.1351858371757403, 0.0313493495823925},
                                     {0.2880711282292934, 0.7118432178101014, 0.0000856539606052},
                                     {0.0000000000000000, 0.0000000000000000, 0.8251046025104602}}};
constexpr Mat3D kXyzD50ToLinPro  = {{{ 1.3457868816471583, -0.2555720873797946, -0.0511018649755453},
                                     {-0.5446307051249019,  1.5082477428451468,  0.0205274474360614},
                                     { 0.0000000000000000,  0.0000000000000000,  1.2119675456389454}}};
constexpr Mat3D kD65ToD50        = {{{ 1.0479298208405488,  0.0229467933410191, -0.0501922295431356},
                                     { 0.0296278156881593,  0.9904344845732490, -0.0170738250293851},
                                     {-0.0092430581525912,  0.0150551448965779,  0.7518742899580008}}};
constexpr Mat3D kD50ToD65        = {{{ 0.9554734527042182, -0.0230985368742614,  0.0632593086610217},
                                     {-0.0283697069632081,  1.0099954580058226,  0.0210413989669430},
                                     { 0.0123140016883199, -0.0205076964334779,  1.3303659366080753}}};
constexpr Mat3D kXyzD65ToOkM1    = {{{ 0.8190224379967030,  0.3619062600528904, -0.1288737815209879},
                                     { 0.0329836539323885,  0.9292868615863434,  0.0361446663506424},
                                     { 0.0481771893596242,  0.2642395317527308,  0.6335478284694309}}};
constexpr Mat3D kOkM1Inv         = {{{ 1.2268798758459243, -0.5578149944602171,  0.2813910456659647},
                                     {-0.0405757452148008,  1.1122868032803170, -0.0717110580655164},
                                     {-0.0763729366746601, -0.4214933324022432,  1.5869240198367816}}};
constexpr Mat3D kOkM2            = {{{ 0.2104542683093140,  0.7936177747023054, -0.0040720430116193},
                                     { 1.9779985324311684, -2.4285922420485799,  0.4505937096174110},
                                     { 0.0259040424655478,  0.7827717124575296, -0.8086757549230774}}};
constexpr Mat3D kOkM2Inv         = {{{1.0,  0.3963377773761749,  0.2158037573099136},
                                     {1.0, -0.1055613458156586, -0.0638541728258133},
                                     {1.0, -0.0894841775298119, -1.2914855480194092}}};

inline double srgb_to_lin(double v) noexcept {
    const double av = std::fabs(v);
    if (av <= kSrgbLinThresh) return v / kSrgbSlope;
    return (v < 0.0 ? -1.0 : 1.0) * std::pow((av + kSrgbOff) / (1.0 + kSrgbOff), kSrgbGamma);
}
inline double lin_to_srgb(double v) noexcept {
    const double av = std::fabs(v);
    if (av <= kSrgbGamThresh) return v * kSrgbSlope;
    return (v < 0.0 ? -1.0 : 1.0) * ((1.0 + kSrgbOff) * std::pow(av, 1.0 / kSrgbGamma) - kSrgbOff);
}
inline double norm_hue(double h) noexcept {
    double r = std::fmod(h, kFullTurnDeg);
    return r < 0.0 ? r + kFullTurnDeg : r;
}
inline std::array<double, 3> xyz_d65_to_oklab(const std::array<double, 3>& xyz) noexcept {
    const auto lms = mul3(kXyzD65ToOkM1, xyz);
    return mul3(kOkM2, {std::cbrt(lms[0]), std::cbrt(lms[1]), std::cbrt(lms[2])});
}
inline std::array<double, 3> oklab_to_xyz_d65(const std::array<double, 3>& lab) noexcept {
    const auto l = mul3(kOkM2Inv, lab);
    return mul3(kOkM1Inv, {l[0] * l[0] * l[0], l[1] * l[1] * l[1], l[2] * l[2] * l[2]});
}
inline std::array<double, 3> srgb_to_space(GravityCssColorInterpolationSpace sp,
                                           const std::array<double, 3>& rgb,
                                           bool& out_hue_powerless) noexcept {
    out_hue_powerless = false;
    if (sp == GRAVITY_COLOR_SPACE_SRGB) return rgb;
    if (sp == GRAVITY_COLOR_SPACE_SRGB_LINEAR) {
        return {srgb_to_lin(rgb[0]), srgb_to_lin(rgb[1]), srgb_to_lin(rgb[2])};
    }
    if (sp == GRAVITY_COLOR_SPACE_HSL) {
        const double mx = std::max({rgb[0], rgb[1], rgb[2]});
        const double mn = std::min({rgb[0], rgb[1], rgb[2]});
        const double d = mx - mn;
        const double l = 0.5 * (mx + mn);
        double h = 0.0, s = 0.0;
        if (d > kAchEps) {
            const double den = std::min(l, 1.0 - l);
            s = (den > kAchEps) ? ((mx - l) / den) : 0.0;
            if (mx == rgb[0]) h = (rgb[1] - rgb[2]) / d + (rgb[1] < rgb[2] ? kHueSextantRedWrap : 0.0);
            else if (mx == rgb[1]) h = (rgb[2] - rgb[0]) / d + kHueSextantGreenOff;
            else h = (rgb[0] - rgb[1]) / d + kHueSextantBlueOff;
            h = norm_hue(h * kHueSectorDeg);
        } else {
            out_hue_powerless = true;
        }
        return {h, s * kPctScale, l * kPctScale};
    }
    if (sp == GRAVITY_COLOR_SPACE_HWB) {
        const double mx = std::max({rgb[0], rgb[1], rgb[2]});
        const double mn = std::min({rgb[0], rgb[1], rgb[2]});
        const double d = mx - mn;
        double h = 0.0;
        if (d > kAchEps) {
            if (mx == rgb[0]) h = (rgb[1] - rgb[2]) / d + (rgb[1] < rgb[2] ? kHueSextantRedWrap : 0.0);
            else if (mx == rgb[1]) h = (rgb[2] - rgb[0]) / d + kHueSextantGreenOff;
            else h = (rgb[0] - rgb[1]) / d + kHueSextantBlueOff;
            h = norm_hue(h * kHueSectorDeg);
        } else {
            out_hue_powerless = true;
        }
        return {h, mn * kPctScale, (1.0 - mx) * kPctScale};
    }
    const auto xyz = mul3(kLinSrgbToXyzD65, {srgb_to_lin(rgb[0]), srgb_to_lin(rgb[1]), srgb_to_lin(rgb[2])});
    switch (sp) {
        case GRAVITY_COLOR_SPACE_XYZ_D65: return xyz;
        case GRAVITY_COLOR_SPACE_XYZ_D50: return mul3(kD65ToD50, xyz);
        case GRAVITY_COLOR_SPACE_DISPLAY_P3: {
            const auto l = mul3(kXyzD65ToLinP3, xyz);
            return {lin_to_srgb(l[0]), lin_to_srgb(l[1]), lin_to_srgb(l[2])};
        }
        case GRAVITY_COLOR_SPACE_A98_RGB: {
            const auto l = mul3(kXyzD65ToLinA98, xyz);
            auto f = [](double v) noexcept { return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), 1.0 / kA98Gamma); };
            return {f(l[0]), f(l[1]), f(l[2])};
        }
        case GRAVITY_COLOR_SPACE_REC2020: {
            const auto l = mul3(kXyzD65ToLin2020, xyz);
            auto f = [](double v) noexcept { return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), 1.0 / kRec2020Gamma); };
            return {f(l[0]), f(l[1]), f(l[2])};
        }
        case GRAVITY_COLOR_SPACE_PROPHOTO_RGB: {
            const auto l = mul3(kXyzD50ToLinPro, mul3(kD65ToD50, xyz));
            auto f = [](double v) noexcept {
                const double av = std::fabs(v);
                return (av <= kProPhotoGamThresh) ? (v * kProPhotoSlope)
                                                  : ((v < 0.0 ? -1.0 : 1.0) * std::pow(av, 1.0 / kProPhotoGamma));
            };
            return {f(l[0]), f(l[1]), f(l[2])};
        }
        case GRAVITY_COLOR_SPACE_OKLAB: return xyz_d65_to_oklab(xyz);
        case GRAVITY_COLOR_SPACE_OKLCH: {
            const auto ok = xyz_d65_to_oklab(xyz);
            const double C = std::hypot(ok[1], ok[2]);
            out_hue_powerless = (C <= kOklchAchEps);
            return {ok[0], C, out_hue_powerless ? 0.0 : norm_hue(std::atan2(ok[2], ok[1]) * kRadToDeg)};
        }
        case GRAVITY_COLOR_SPACE_LAB:
        case GRAVITY_COLOR_SPACE_LCH: {
            const auto d50 = mul3(kD65ToD50, xyz);
            auto f = [](double t) noexcept { return (t > kLabEps) ? std::cbrt(t) : ((kLabKappa * t + kLabOffset) / kLabLScale); };
            const double fx = f(d50[0] / kLabWx), fy = f(d50[1] / kLabWy), fz = f(d50[2] / kLabWz);
            const std::array<double, 3> lab{kLabLScale * fy - kLabOffset, kLabAScale * (fx - fy), kLabBScale * (fy - fz)};
            if (sp == GRAVITY_COLOR_SPACE_LAB) return lab;
            const double C = std::hypot(lab[1], lab[2]);
            out_hue_powerless = (C <= kLchAchEps);
            return {lab[0], C, out_hue_powerless ? 0.0 : norm_hue(std::atan2(lab[2], lab[1]) * kRadToDeg)};
        }
        default: return rgb;
    }
}
inline std::array<double, 3> space_to_srgb(GravityCssColorInterpolationSpace sp,
                                           const std::array<double, 3>& c) noexcept {
    if (sp == GRAVITY_COLOR_SPACE_SRGB) return c;
    if (sp == GRAVITY_COLOR_SPACE_SRGB_LINEAR) {
        return {lin_to_srgb(c[0]), lin_to_srgb(c[1]), lin_to_srgb(c[2])};
    }
    if (sp == GRAVITY_COLOR_SPACE_HSL) {
        const double h = norm_hue(c[0]), s = c[1] / kPctScale, l = c[2] / kPctScale;
        auto f = [&](double n) noexcept {
            const double k = std::fmod(n + h / kHueSectorHalfDeg, kHueSectorWrap);
            const double a = s * std::min(l, 1.0 - l);
            return l - a * std::max(-1.0, std::min({k - kHslRampLow, kHslRampHigh - k, 1.0}));
        };
        return {f(kHslFRedOff), f(kHslFGreenOff), f(kHslFBlueOff)};
    }
    if (sp == GRAVITY_COLOR_SPACE_HWB) {
        const double h = norm_hue(c[0]), w = c[1] / kPctScale, b = c[2] / kPctScale;
        if (w + b >= 1.0) {
            const double g = (w + b > 0.0) ? (w / (w + b)) : 0.0;
            return {g, g, g};
        }
        const auto rgb = space_to_srgb(GRAVITY_COLOR_SPACE_HSL, {h, kPctScale, kHwbMidLightnessPct});
        const double fac = 1.0 - w - b;
        return {rgb[0] * fac + w, rgb[1] * fac + w, rgb[2] * fac + w};
    }
    std::array<double, 3> xyz{};
    switch (sp) {
        case GRAVITY_COLOR_SPACE_XYZ_D65: xyz = c; break;
        case GRAVITY_COLOR_SPACE_XYZ_D50: xyz = mul3(kD50ToD65, c); break;
        case GRAVITY_COLOR_SPACE_DISPLAY_P3:
            xyz = mul3(kLinP3ToXyzD65, {srgb_to_lin(c[0]), srgb_to_lin(c[1]), srgb_to_lin(c[2])});
            break;
        case GRAVITY_COLOR_SPACE_A98_RGB: {
            auto f = [](double v) noexcept { return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), kA98Gamma); };
            xyz = mul3(kLinA98ToXyzD65, {f(c[0]), f(c[1]), f(c[2])});
            break;
        }
        case GRAVITY_COLOR_SPACE_REC2020: {
            auto f = [](double v) noexcept { return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), kRec2020Gamma); };
            xyz = mul3(kLin2020ToXyzD65, {f(c[0]), f(c[1]), f(c[2])});
            break;
        }
        case GRAVITY_COLOR_SPACE_PROPHOTO_RGB: {
            auto f = [](double v) noexcept {
                const double av = std::fabs(v);
                return (av <= kProPhotoLinThresh) ? (v / kProPhotoSlope)
                                                  : ((v < 0.0 ? -1.0 : 1.0) * std::pow(av, kProPhotoGamma));
            };
            xyz = mul3(kD50ToD65, mul3(kLinProToXyzD50, {f(c[0]), f(c[1]), f(c[2])}));
            break;
        }
        case GRAVITY_COLOR_SPACE_OKLAB: xyz = oklab_to_xyz_d65(c); break;
        case GRAVITY_COLOR_SPACE_OKLCH: {
            const double rad = c[2] * kDegToRad;
            xyz = oklab_to_xyz_d65({c[0], c[1] * std::cos(rad), c[1] * std::sin(rad)});
            break;
        }
        case GRAVITY_COLOR_SPACE_LAB:
        case GRAVITY_COLOR_SPACE_LCH: {
            std::array<double, 3> lab = c;
            if (sp == GRAVITY_COLOR_SPACE_LCH) {
                const double rad = c[2] * kDegToRad;
                lab = {c[0], c[1] * std::cos(rad), c[1] * std::sin(rad)};
            }
            const double fy = (lab[0] + kLabOffset) / kLabLScale;
            const double fx = lab[1] / kLabAScale + fy;
            const double fz = fy - lab[2] / kLabBScale;
            const double xr = (fx * fx * fx > kLabEps) ? (fx * fx * fx) : ((kLabLScale * fx - kLabOffset) / kLabKappa);
            const double yr = (lab[0] > kLabKappa * kLabEps) ? (fy * fy * fy) : (lab[0] / kLabKappa);
            const double zr = (fz * fz * fz > kLabEps) ? (fz * fz * fz) : ((kLabLScale * fz - kLabOffset) / kLabKappa);
            xyz = mul3(kD50ToD65, {xr * kLabWx, yr * kLabWy, zr * kLabWz});
            break;
        }
        default: return c;
    }
    const auto lin = mul3(kXyzD65ToLinSrgb, xyz);
    return {lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])};
}
inline GravityCssColor gamut_map_srgb_to_u8(const std::array<double, 3>& rgb, double alpha01) noexcept {
    auto clamp01d = [](double v) noexcept { return std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0; };
    auto u8 = [&](double v) noexcept -> uint8_t {
        return static_cast<uint8_t>(std::floor(clamp01d(v) * kChMax + 0.5 + kRoundHalfUpEps));
    };
    const uint8_t a8 = u8(alpha01);
    if (rgb[0] >= 0.0 && rgb[0] <= 1.0 && rgb[1] >= 0.0 && rgb[1] <= 1.0 && rgb[2] >= 0.0 && rgb[2] <= 1.0) {
        return GravityCssColor{u8(rgb[0]), u8(rgb[1]), u8(rgb[2]), a8};
    }
    const auto xyz = mul3(kLinSrgbToXyzD65, {srgb_to_lin(rgb[0]), srgb_to_lin(rgb[1]), srgb_to_lin(rgb[2])});
    const auto ok = xyz_d65_to_oklab(xyz);
    const double L = ok[0];
    if (!std::isfinite(L) || L <= GRAVITY_CSS_COLOR_OKLAB_L_MIN) return GravityCssColor{0U, 0U, 0U, a8};
    if (L >= GRAVITY_CSS_COLOR_OKLAB_L_MAX) {
        const uint8_t mx = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        return GravityCssColor{mx, mx, mx, a8};
    }
    const double C = std::hypot(ok[1], ok[2]);
    const double H = std::atan2(ok[2], ok[1]);
    const double cosH = std::cos(H), sinH = std::sin(H);
    auto ok_to_srgb = [&](double ch) noexcept -> std::array<double, 3> {
        const auto lin = mul3(kXyzD65ToLinSrgb, oklab_to_xyz_d65({L, ch * cosH, ch * sinH}));
        return {lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])};
    };
    auto de_ok = [&](const std::array<double, 3>& cl, const std::array<double, 3>& ref_ok) noexcept -> double {
        const auto cok = xyz_d65_to_oklab(
            mul3(kLinSrgbToXyzD65, {srgb_to_lin(cl[0]), srgb_to_lin(cl[1]), srgb_to_lin(cl[2])}));
        const double dl = cok[0] - ref_ok[0], da = cok[1] - ref_ok[1], db = cok[2] - ref_ok[2];
        return std::sqrt(dl * dl + da * da + db * db);
    };
    std::array<double, 3> best{clamp01d(rgb[0]), clamp01d(rgb[1]), clamp01d(rgb[2])};
    if (de_ok(best, ok) < GRAVITY_CSS_COLOR_GAMUT_JND) {
        return GravityCssColor{u8(best[0]), u8(best[1]), u8(best[2]), a8};
    }
    double lo = 0.0, hi = C;
    bool min_in = true;
    for (int it = 0; it < GRAVITY_CSS_COLOR_GAMUT_MAX_ITER && (hi - lo) > GRAVITY_CSS_COLOR_GAMUT_EPSILON; ++it) {
        const double mid = 0.5 * (lo + hi);
        const auto cur = ok_to_srgb(mid);
        if (min_in && cur[0] >= 0.0 && cur[0] <= 1.0 && cur[1] >= 0.0 && cur[1] <= 1.0 && cur[2] >= 0.0 && cur[2] <= 1.0) {
            lo = mid;
            best = cur;
            continue;
        }
        const std::array<double, 3> cl{clamp01d(cur[0]), clamp01d(cur[1]), clamp01d(cur[2])};
        const double dist = de_ok(cl, {L, mid * cosH, mid * sinH});
        if (dist < GRAVITY_CSS_COLOR_GAMUT_JND) {
            best = cl;
            if ((GRAVITY_CSS_COLOR_GAMUT_JND - dist) < GRAVITY_CSS_COLOR_GAMUT_EPSILON) break;
            min_in = false;
            lo = mid;
        } else {
            hi = mid;
        }
    }
    if (min_in) best = ok_to_srgb(lo);
    return GravityCssColor{u8(best[0]), u8(best[1]), u8(best[2]), a8};
}
inline double interp_hue_deg(double h1, double h2, double u, GravityCssHueInterpolation method) noexcept {
    h1 = norm_hue(h1);
    h2 = norm_hue(h2);
    const double diff = h2 - h1;
    switch (method) {
        case GRAVITY_HUE_INTERP_LONGER:
            if (diff > 0.0 && diff < kHalfTurnDeg) h1 += kFullTurnDeg;
            else if (diff > -kHalfTurnDeg && diff <= 0.0) h2 += kFullTurnDeg;
            break;
        case GRAVITY_HUE_INTERP_INCREASING:
            if (h2 < h1) h2 += kFullTurnDeg;
            break;
        case GRAVITY_HUE_INTERP_DECREASING:
            if (h1 < h2) h1 += kFullTurnDeg;
            break;
        case GRAVITY_HUE_INTERP_SHORTER:
        default:
            if (diff > kHalfTurnDeg) h1 += kFullTurnDeg;
            else if (diff < -kHalfTurnDeg) h2 += kFullTurnDeg;
            break;
    }
    return norm_hue(h1 + (h2 - h1) * u);
}

} /* namespace grad_color4 */

struct ResolvedGradientD {
    GravityCssGradient grad{};
    std::array<double, GRAVITY_CSS_MAX_GRADIENT_STOPS> stop_pos{};
};

GravityCssColor sample_gradient_stop_d(const GravityCssGradient& grad,
                                       const double* stop_pos,
                                       double t) noexcept {
    if (grad.stop_count == 0U) return GravityCssColor{};
    if (std::isnan(t)) return grad.stops[0].color;
    const auto pos_at = [&](uint8_t idx) noexcept -> double {
        return (stop_pos != nullptr) ? stop_pos[idx] : static_cast<double>(grad.stops[idx].position);
    };
    if (t <= pos_at(0U) || grad.stop_count == 1U) return grad.stops[0].color;
    const uint8_t last = static_cast<uint8_t>(grad.stop_count - 1U);
    if (t >= pos_at(last)) return grad.stops[last].color;

    const GravityCssColorInterpolationSpace sp =
        (grad.color_space != GRAVITY_COLOR_SPACE_SRGB)
            ? grad.color_space
            : (grad.srgb_linear ? GRAVITY_COLOR_SPACE_SRGB_LINEAR : GRAVITY_COLOR_SPACE_SRGB);

    for (uint8_t i = 0U; i < last; ++i) {
        const double p0 = pos_at(i);
        const double p1 = pos_at(static_cast<uint8_t>(i + 1U));
        const auto& s0 = grad.stops[i];
        const auto& s1 = grad.stops[i + 1U];
        if (t >= p0 && t <= p1) {
            const double span = p1 - p0;
            const double u = (std::isfinite(span) && span > kGradAlphaEpsD)
                                 ? std::clamp((t - p0) / span, 0.0, 1.0)
                                 : 1.0;
            const double w0 = 1.0 - u;
            const double a0 = static_cast<double>(s0.color.a) / grad_color4::kChMax;
            const double a1 = static_cast<double>(s1.color.a) / grad_color4::kChMax;
            const double out_a = a0 * w0 + a1 * u;

            if (sp == GRAVITY_COLOR_SPACE_SRGB) {
                /* CSS Images 3/4 & CSS Color 4 §12.3: premultiplied sRGB interpolation. */
                if (out_a <= grad_color4::kAchEps) return GravityCssColor{0U, 0U, 0U, 0U};
                const double inv_a = 1.0 / out_a;
                const long max_ch = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
                const double r = (s0.color.r * a0 * w0 + s1.color.r * a1 * u) * inv_a;
                const double g = (s0.color.g * a0 * w0 + s1.color.g * a1 * u) * inv_a;
                const double b = (s0.color.b * a0 * w0 + s1.color.b * a1 * u) * inv_a;
                return GravityCssColor{
                    static_cast<uint8_t>(std::clamp(std::lround(r), 0L, max_ch)),
                    static_cast<uint8_t>(std::clamp(std::lround(g), 0L, max_ch)),
                    static_cast<uint8_t>(std::clamp(std::lround(b), 0L, max_ch)),
                    static_cast<uint8_t>(std::clamp(std::lround(out_a * grad_color4::kChMax), 0L, max_ch))};
            }

            const std::array<double, 3> rgb0{
                static_cast<double>(s0.color.r) / grad_color4::kChMax,
                static_cast<double>(s0.color.g) / grad_color4::kChMax,
                static_cast<double>(s0.color.b) / grad_color4::kChMax};
            const std::array<double, 3> rgb1{
                static_cast<double>(s1.color.r) / grad_color4::kChMax,
                static_cast<double>(s1.color.g) / grad_color4::kChMax,
                static_cast<double>(s1.color.b) / grad_color4::kChMax};
            bool h0_miss = false, h1_miss = false;
            const auto c0 = grad_color4::srgb_to_space(sp, rgb0, h0_miss);
            const auto c1 = grad_color4::srgb_to_space(sp, rgb1, h1_miss);
            const int hue_idx =
                (sp == GRAVITY_COLOR_SPACE_HSL || sp == GRAVITY_COLOR_SPACE_HWB)
                    ? 0
                    : ((sp == GRAVITY_COLOR_SPACE_LCH || sp == GRAVITY_COLOR_SPACE_OKLCH) ? 2 : -1);

            std::array<double, 3> ci{};
            for (size_t k = 0U; k < 3U; ++k) {
                if (static_cast<int>(k) == hue_idx) {
                    if (h0_miss && h1_miss) {
                        ci[k] = 0.0;
                    } else {
                        /* CSS Color 4 §12.2 & §12.4: carry forward powerless hue before hue interpolation. */
                        const double h0 = h0_miss ? c1[k] : c0[k];
                        const double h1 = h1_miss ? c0[k] : c1[k];
                        ci[k] = grad_color4::interp_hue_deg(h0, h1, u, grad.hue_interpolation);
                    }
                } else if (out_a > grad_color4::kAchEps &&
                           (a0 < 1.0 - grad_color4::kAlphaPremulEps || a1 < 1.0 - grad_color4::kAlphaPremulEps)) {
                    ci[k] = (c0[k] * a0 * w0 + c1[k] * a1 * u) / out_a;
                } else {
                    ci[k] = c0[k] * w0 + c1[k] * u;
                }
            }
            const auto out_rgb = grad_color4::space_to_srgb(sp, ci);
            return grad_color4::gamut_map_srgb_to_u8(out_rgb, out_a);
        }
    }
    return grad.stops[last].color;
}

GravityCssColor sample_gradient_stop(const GravityCssGradient& grad, float t) noexcept {
    return sample_gradient_stop_d(grad, nullptr, static_cast<double>(t));
}

double wrap_repeating_t_d(const ResolvedGradientD& rg, double t, bool repeating) noexcept {
    if (!repeating || rg.grad.stop_count < 2U || !std::isfinite(t)) return t;
    const double p0 = rg.stop_pos[0];
    const double p1 = rg.stop_pos[rg.grad.stop_count - 1U];
    const double span = p1 - p0;
    if (!std::isfinite(span) || span <= kGradAlphaEpsD) return std::clamp(t, 0.0, 1.0);
    const double r = std::fmod(t - p0, span);
    return p0 + (r < 0.0 ? r + span : r);
}

void compute_radial_radii_d(float angle_code,
                            float cx_pct,
                            float cy_pct,
                            const GravityRect& tile,
                            double& out_gcx,
                            double& out_gcy,
                            double& out_rx,
                            double& out_ry) noexcept {
    const double tx = static_cast<double>(tile.x);
    const double ty = static_cast<double>(tile.y);
    const double tw = static_cast<double>(tile.width);
    const double th = static_cast<double>(tile.height);
    out_gcx = std::isinf(cx_pct)
                  ? (tx + (cx_pct > 0.0F ? kGradInfFiniteProxyD : -kGradInfFiniteProxyD))
                  : (tx + tw * (static_cast<double>(cx_pct) / kGradPercentDivisorD));
    out_gcy = std::isinf(cy_pct)
                  ? (ty + (cy_pct > 0.0F ? kGradInfFiniteProxyD : -kGradInfFiniteProxyD))
                  : (ty + th * (static_cast<double>(cy_pct) / kGradPercentDivisorD));
    const double dx_min = std::min(std::fabs(out_gcx - tx), std::fabs(tx + tw - out_gcx));
    const double dx_max = std::max(std::fabs(out_gcx - tx), std::fabs(tx + tw - out_gcx));
    const double dy_min = std::min(std::fabs(out_gcy - ty), std::fabs(ty + th - out_gcy));
    const double dy_max = std::max(std::fabs(out_gcy - ty), std::fabs(ty + th - out_gcy));
    const int code = static_cast<int>(std::lround(angle_code));
    const bool is_circle = (code >= 4 && code <= 7);
    const int extent = (code >= 0 && code <= 7) ? (code & 3) : 0;
    if (is_circle) {
        double rad = 0.0;
        if (extent == 1) rad = std::min(dx_min, dy_min);                   /* closest-side */
        else if (extent == 2) rad = std::max(dx_max, dy_max);              /* farthest-side */
        else if (extent == 3) rad = std::hypot(dx_min, dy_min);            /* closest-corner */
        else rad = std::hypot(dx_max, dy_max);                             /* farthest-corner */
        out_rx = out_ry = std::max(kGradAlphaEpsD, rad);
    } else {
        if (extent == 1) { out_rx = dx_min; out_ry = dy_min; }             /* closest-side */
        else if (extent == 2) { out_rx = dx_max; out_ry = dy_max; }        /* farthest-side */
        else if (extent == 3) { out_rx = dx_min * kGradSqrt2D; out_ry = dy_min * kGradSqrt2D; } /* closest-corner */
        else { out_rx = dx_max * kGradSqrt2D; out_ry = dy_max * kGradSqrt2D; }                  /* farthest-corner */
        out_rx = std::max(kGradAlphaEpsD, out_rx);
        out_ry = std::max(kGradAlphaEpsD, out_ry);
    }
}

void compute_linear_dir(const GravityCssGradient& grad,
                        float cx_pct,
                        float cy_pct,
                        const GravityRect& tile,
                        float& out_dx,
                        float& out_dy) noexcept {
    constexpr float kCenterPct = 50.0F;
    if (std::fabs(cx_pct - kCenterPct) > 1.0F || std::fabs(cy_pct - kCenterPct) > 1.0F) {
        /* CSS Images 3 §3.4.1: corner-to-corner magic gradient perpendicular to the opposite diagonal. */
        const float sx = (cx_pct > kCenterPct) ? 1.0F : -1.0F;
        const float sy = (cy_pct > kCenterPct) ? 1.0F : -1.0F;
        const float vx = sx * std::max(kAlphaEps, tile.height);
        const float vy = sy * std::max(kAlphaEps, tile.width);
        const float len = std::max(kAlphaEps, std::hypot(vx, vy));
        out_dx = vx / len;
        out_dy = vy / len;
        return;
    }
    const float rad = grad.angle_deg * (kPiFloat / kHalfCircleDegFloat);
    out_dx = std::sin(rad);
    out_dy = -std::cos(rad);
}

ResolvedGradientD resolve_gradient_stops_for_tile_d(const GravityCssGradient& src,
                                                    GravityCssGradientKind kind,
                                                    float cx_pct,
                                                    float cy_pct,
                                                    const GravityRect& tile) noexcept {
    ResolvedGradientD out{};
    out.grad = src;
    if (out.grad.stop_count == 0U) return out;
    double grad_len = 1.0;
    if (kind == GRAVITY_GRADIENT_LINEAR) {
        float dx = 0.0F, dy = 0.0F;
        compute_linear_dir(out.grad, cx_pct, cy_pct, tile, dx, dy);
        const double hw = static_cast<double>(tile.width) * kGradDoubleHalf;
        const double hh = static_cast<double>(tile.height) * kGradDoubleHalf;
        grad_len = std::max(kGradAlphaEpsD, 2.0 * (std::fabs(static_cast<double>(dx)) * hw +
                                                   std::fabs(static_cast<double>(dy)) * hh));
    } else if (kind == GRAVITY_GRADIENT_RADIAL) {
        double gcx = 0.0, gcy = 0.0, rx = 1.0, ry = 1.0;
        compute_radial_radii_d(out.grad.angle_deg, cx_pct, cy_pct, tile, gcx, gcy, rx, ry);
        grad_len = std::max(rx, ry);
    }

    for (uint8_t i = 0U; i < out.grad.stop_count; ++i) {
        double p = static_cast<double>(out.grad.stops[i].position);
        if (out.grad.stops[i].is_length_px) {
            if (std::isinf(p)) {
                p = (p > 0.0) ? (kGradInfFiniteProxyD / grad_len) : (-kGradInfFiniteProxyD / grad_len);
            } else {
                p = p / grad_len;
            }
            out.grad.stops[i].is_length_px = false;
            out.grad.stops[i].offset_px = 0.0F;
        } else if (std::fabs(out.grad.stops[i].offset_px) > 0.0F) {
            p += static_cast<double>(out.grad.stops[i].offset_px) / grad_len;
            out.grad.stops[i].offset_px = 0.0F;
        }
        out.stop_pos[i] = p;
    }
    if (!out.grad.stops[0].has_position) {
        out.stop_pos[0] = 0.0;
        out.grad.stops[0].has_position = true;
    }
    const uint8_t last = static_cast<uint8_t>(out.grad.stop_count - 1U);
    if (!out.grad.stops[last].has_position) {
        out.stop_pos[last] = 1.0;
        out.grad.stops[last].has_position = true;
    }
    for (uint8_t k = 0U; k < out.grad.stop_count; ++k) {
        if (!out.grad.stops[k].has_position && k > 0U && k < last) {
            uint8_t next_set = static_cast<uint8_t>(k + 1U);
            while (next_set < last && !out.grad.stops[next_set].has_position) ++next_set;
            const double p0 = out.stop_pos[k - 1U];
            const double p1 = out.stop_pos[next_set];
            const double span = static_cast<double>(next_set - (k - 1U));
            for (uint8_t m = k; m < next_set; ++m) {
                out.stop_pos[m] = p0 + (p1 - p0) * (static_cast<double>(m - (k - 1U)) / span);
                out.grad.stops[m].has_position = true;
            }
        }
    }
    double max_pos = out.stop_pos[0];
    for (uint8_t k = 1U; k < out.grad.stop_count; ++k) {
        if (out.stop_pos[k] < max_pos) {
            out.stop_pos[k] = max_pos;
        } else {
            max_pos = out.stop_pos[k];
        }
    }
    for (uint8_t k = 0U; k < out.grad.stop_count; ++k) {
        out.grad.stops[k].position = static_cast<float>(out.stop_pos[k]);
    }
    return out;
}

GravityCssColor eval_gradient_at_d(const ResolvedGradientD& rg,
                                   GravityCssGradientKind kind,
                                   bool repeating,
                                   float cx_pct,
                                   float cy_pct,
                                   const GravityRect& tile,
                                   float px,
                                   float py) noexcept {
    if (rg.grad.stop_count == 1U) return rg.grad.stops[0].color;
    double t = 0.0;
    if (kind == GRAVITY_GRADIENT_LINEAR) {
        float dx = 0.0F, dy = 0.0F;
        compute_linear_dir(rg.grad, cx_pct, cy_pct, tile, dx, dy);
        const double hw = static_cast<double>(tile.width) * kGradDoubleHalf;
        const double hh = static_cast<double>(tile.height) * kGradDoubleHalf;
        const double cx = static_cast<double>(tile.x) + hw;
        const double cy = static_cast<double>(tile.y) + hh;
        const double half_len = std::max(
            kGradAlphaEpsD, std::fabs(static_cast<double>(dx)) * hw + std::fabs(static_cast<double>(dy)) * hh);
        t = ((static_cast<double>(px) - cx) * static_cast<double>(dx) +
             (static_cast<double>(py) - cy) * static_cast<double>(dy)) /
                (2.0 * half_len) +
            kGradDoubleHalf;
    } else if (kind == GRAVITY_GRADIENT_RADIAL) {
        double gcx = 0.0, gcy = 0.0, rx = 1.0, ry = 1.0;
        compute_radial_radii_d(rg.grad.angle_deg, cx_pct, cy_pct, tile, gcx, gcy, rx, ry);
        t = std::hypot((static_cast<double>(px) - gcx) / rx, (static_cast<double>(py) - gcy) / ry);
    } else {
        const double fx = static_cast<double>(cx_pct) / kGradPercentDivisorD;
        const double fy = static_cast<double>(cy_pct) / kGradPercentDivisorD;
        const double gcx = static_cast<double>(tile.x) + static_cast<double>(tile.width) * fx;
        const double gcy = static_cast<double>(tile.y) + static_cast<double>(tile.height) * fy;
        constexpr double kTwoPiD = 2.0 * 3.14159265358979323846;
        constexpr double kFullDegD = 360.0;
        double ang = std::atan2(static_cast<double>(px) - gcx, -(static_cast<double>(py) - gcy));
        if (ang < 0.0) ang += kTwoPiD;
        double norm = ang / kTwoPiD - (static_cast<double>(rg.grad.angle_deg) / kFullDegD);
        norm -= std::floor(norm);
        t = norm;
    }
    return sample_gradient_stop_d(rg.grad, rg.stop_pos.data(), wrap_repeating_t_d(rg, t, repeating));
}

GravityCssGradient resolve_gradient_stops_for_tile(const GravityCssGradient& src,
                                                   GravityCssGradientKind kind,
                                                   float cx_pct,
                                                   float cy_pct,
                                                   const GravityRect& tile) noexcept {
    return resolve_gradient_stops_for_tile_d(src, kind, cx_pct, cy_pct, tile).grad;
}

GravityCssColor eval_gradient_at(const GravityCssGradient& grad,
                                 GravityCssGradientKind kind,
                                 bool repeating,
                                 float cx_pct,
                                 float cy_pct,
                                 const GravityRect& tile,
                                 float px,
                                 float py) noexcept {
    ResolvedGradientD rg{};
    rg.grad = grad;
    for (uint8_t k = 0U; k < grad.stop_count && k < GRAVITY_CSS_MAX_GRADIENT_STOPS; ++k) {
        rg.stop_pos[k] = static_cast<double>(grad.stops[k].position);
    }
    return eval_gradient_at_d(rg, kind, repeating, cx_pct, cy_pct, tile, px, py);
}

bool compute_gradient_tile_pos(const GravityPaintCommand& cmd,
                               float fcx,
                               float fcy,
                               const GravityRect& base_tile,
                               float& out_lx,
                               float& out_ly) noexcept {
    auto resolve_axis_mode = [](GravityCssBgRepeatAxis ax, GravityCssBgRepeat leg, bool is_x) noexcept {
        if (ax != GRAVITY_BG_REPEAT_AXIS_INHERIT) return ax;
        if (leg == GRAVITY_BG_NO_REPEAT) return GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
        if (leg == GRAVITY_BG_REPEAT_X) return is_x ? GRAVITY_BG_REPEAT_AXIS_REPEAT : GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
        if (leg == GRAVITY_BG_REPEAT_Y) return is_x ? GRAVITY_BG_REPEAT_AXIS_NO_REPEAT : GRAVITY_BG_REPEAT_AXIS_REPEAT;
        if (leg == GRAVITY_BG_REPEAT_ROUND) return GRAVITY_BG_REPEAT_AXIS_ROUND;
        if (leg == GRAVITY_BG_REPEAT_SPACE) return GRAVITY_BG_REPEAT_AXIS_SPACE;
        return GRAVITY_BG_REPEAT_AXIS_REPEAT;
    };
    const GravityCssBgRepeatAxis rx = resolve_axis_mode(cmd.bg_repeat_x, cmd.bg_repeat, true);
    const GravityCssBgRepeatAxis ry = resolve_axis_mode(cmd.bg_repeat_y, cmd.bg_repeat, false);

    auto map_axis = [](float rel, float tile_sz, float origin_sz, GravityCssBgRepeatAxis mode, float& out_local) noexcept -> bool {
        if (tile_sz <= kAlphaEps) return false;
        if (mode == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT) {
            if (rel < 0.0F || rel >= tile_sz) return false;
            out_local = rel;
            return true;
        }
        if (mode == GRAVITY_BG_REPEAT_AXIS_SPACE) {
            const float avail = (origin_sz > 0.0F) ? origin_sz : tile_sz;
            const float n = std::floor(avail / tile_sz);
            if (n < 2.0F) {
                if (rel < 0.0F || rel >= tile_sz) return false;
                out_local = rel;
                return true;
            }
            const float stride = tile_sz + (avail - n * tile_sz) / (n - 1.0F);
            float m = std::fmod(rel, stride);
            if (m < 0.0F) m += stride;
            if (m >= tile_sz) return false;
            out_local = m;
            return true;
        }
        float m = std::fmod(rel, tile_sz);
        if (m < 0.0F) m += tile_sz;
        out_local = m;
        return true;
    };

    const float orig_w = (cmd.bg_pos_x_is_px && cmd.bg_pos_x_pct > 0.0F) ? cmd.bg_pos_x_pct : cmd.rect.width;
    const float orig_h = (cmd.bg_pos_y_is_px && cmd.bg_pos_y_pct > 0.0F) ? cmd.bg_pos_y_pct : cmd.rect.height;
    float lx_rel = 0.0F, ly_rel = 0.0F;
    if (!map_axis(fcx - base_tile.x, base_tile.width, orig_w, rx, lx_rel)) return false;
    if (!map_axis(fcy - base_tile.y, base_tile.height, orig_h, ry, ly_rel)) return false;
    out_lx = base_tile.x + lx_rel;
    out_ly = base_tile.y + ly_rel;
    return true;
}

void fill_gradient_aa(const PixelSurface& surf,
                      const GravityPaintCommand& cmd,
                      const GravityRect& scissor,
                      bool use_simd,
                      const ClipMaskView* clip_mask = nullptr) noexcept {
    if (!cmd.gradient.has_gradient || cmd.gradient.stop_count < 1U ||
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
        (cmd.bg_size_kind == GRAVITY_BG_SIZE_EXPLICIT || cmd.bg_repeat != GRAVITY_BG_REPEAT ||
         cmd.bg_repeat_x == GRAVITY_BG_REPEAT_AXIS_SPACE || cmd.bg_repeat_y == GRAVITY_BG_REPEAT_AXIS_SPACE ||
         cmd.bg_repeat_x == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT || cmd.bg_repeat_y == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT);
    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    const bool has_radius = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                             cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);

    const ResolvedGradientD resolved_grad = resolve_gradient_stops_for_tile_d(
        cmd.gradient, gkind, cmd.gradient_cx_pct, cmd.gradient_cy_pct, base_tile);

    bool all_stops_opaque = true;
    for (uint8_t s = 0U; s < resolved_grad.grad.stop_count; ++s) {
        if (resolved_grad.grad.stops[s].color.a < static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)) {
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
            const GravityCssColor col = eval_gradient_at_d(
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
                        const GravityCssColor col = eval_gradient_at_d(
                            resolved_grad, gkind, cmd.gradient_repeating, cmd.gradient_cx_pct,
                            cmd.gradient_cy_pct, base_tile, fcx, fcy);
                        uint8_t* p = dst + static_cast<size_t>(k) * kRgbaBytesPerPixel;
                        p[0] = col.r; p[1] = col.g; p[2] = col.b; p[3] = col.a;
                    }
                } else {
                    for (int k = 0; k < chunk_px; ++k) {
                        const float fcx = static_cast<float>(cur_x + k) + kHalf;
                        const GravityCssColor col = eval_gradient_at_d(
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
                const GravityCssColor col = eval_gradient_at_d(
                    resolved_grad, gkind, cmd.gradient_repeating, cmd.gradient_cx_pct,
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
        const float bt = (cmd.border_styles[0] != GRAVITY_BORDER_NONE && cmd.border_styles[0] != GRAVITY_BORDER_HIDDEN)
                             ? std::max(0.0F, cmd.border_widths.top)
                             : 0.0F;
        const float br = (cmd.border_styles[1] != GRAVITY_BORDER_NONE && cmd.border_styles[1] != GRAVITY_BORDER_HIDDEN)
                             ? std::max(0.0F, cmd.border_widths.right)
                             : 0.0F;
        const float bb = (cmd.border_styles[2] != GRAVITY_BORDER_NONE && cmd.border_styles[2] != GRAVITY_BORDER_HIDDEN)
                             ? std::max(0.0F, cmd.border_widths.bottom)
                             : 0.0F;
        const float bl = (cmd.border_styles[3] != GRAVITY_BORDER_NONE && cmd.border_styles[3] != GRAVITY_BORDER_HIDDEN)
                             ? std::max(0.0F, cmd.border_widths.left)
                             : 0.0F;
        auto col_eq = [](GravityCssColor a, GravityCssColor b) noexcept -> bool {
            return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
        };
        const bool all_solid_or_zero =
            (bt <= 0.0F || cmd.border_styles[0] == GRAVITY_BORDER_SOLID) &&
            (br <= 0.0F || cmd.border_styles[1] == GRAVITY_BORDER_SOLID) &&
            (bb <= 0.0F || cmd.border_styles[2] == GRAVITY_BORDER_SOLID) &&
            (bl <= 0.0F || cmd.border_styles[3] == GRAVITY_BORDER_SOLID);
        const bool has_adj_diff_color =
            (bt > 0.0F && br > 0.0F && !col_eq(cmd.border_colors[0], cmd.border_colors[1])) ||
            (br > 0.0F && bb > 0.0F && !col_eq(cmd.border_colors[1], cmd.border_colors[2])) ||
            (bb > 0.0F && bl > 0.0F && !col_eq(cmd.border_colors[2], cmd.border_colors[3])) ||
            (bl > 0.0F && bt > 0.0F && !col_eq(cmd.border_colors[3], cmd.border_colors[0]));
        if (all_solid_or_zero && has_adj_diff_color) {
            /* CSS Backgrounds 3 §4.4: exact mitered border trapezoids/triangles where adjacent colors differ. */
            int mx0 = 0, my0 = 0, mx1 = 0, my1 = 0;
            if (!compute_clipped_bounds(surf, cmd.rect, scissor, mx0, my0, mx1, my1)) return;
            const float ox0 = cmd.rect.x;
            const float oy0 = cmd.rect.y;
            const float ox1 = cmd.rect.x + cmd.rect.width;
            const float oy1 = cmd.rect.y + cmd.rect.height;
            const float ix0_f = ox0 + bl;
            const float iy0_f = oy0 + bt;
            const float ix1_f = ox1 - br;
            const float iy1_f = oy1 - bb;
            const float tl_len = std::hypot(bl, bt);
            const float tr_len = std::hypot(br, bt);
            const float br_len = std::hypot(br, bb);
            const float bl_len = std::hypot(bl, bb);
            for (int py = my0; py < my1; ++py) {
                const float fcy = static_cast<float>(py) + kHalf;
                const float cy_cov = std::clamp(std::min(fcy - oy0, oy1 - fcy) + kHalf, 0.0F, 1.0F);
                if (cy_cov <= kAlphaEps) continue;
                for (int px = mx0; px < mx1; ++px) {
                    const float fcx = static_cast<float>(px) + kHalf;
                    if (fcx >= ix0_f && fcx <= ix1_f && fcy >= iy0_f && fcy <= iy1_f) continue;
                    const float cx_cov = std::clamp(std::min(fcx - ox0, ox1 - fcx) + kHalf, 0.0F, 1.0F);
                    const float edge_cov = cx_cov * cy_cov * eval_clip_mask(fcx, fcy, clip_mask);
                    if (edge_cov <= kAlphaEps) continue;

                    const bool in_l = (bl > 0.0F && fcx < ix0_f);
                    const bool in_r = (br > 0.0F && fcx > ix1_f);
                    const bool in_t = (bt > 0.0F && fcy < iy0_f);
                    const bool in_b = (bb > 0.0F && fcy > iy1_f);

                    size_t side_a = 4U;
                    size_t side_b = 4U;
                    float frac_a = 1.0F;
                    if (in_t && in_l && tl_len > kAlphaEps) {
                        const float sd = ((fcx - ox0) * bt - (fcy - oy0) * bl) / tl_len;
                        side_a = 0U;
                        side_b = 3U;
                        frac_a = std::clamp(kHalf + sd, 0.0F, 1.0F);
                    } else if (in_t && in_r && tr_len > kAlphaEps) {
                        const float sd = ((ox1 - fcx) * bt - (fcy - oy0) * br) / tr_len;
                        side_a = 0U;
                        side_b = 1U;
                        frac_a = std::clamp(kHalf + sd, 0.0F, 1.0F);
                    } else if (in_b && in_r && br_len > kAlphaEps) {
                        const float sd = ((ox1 - fcx) * bb - (oy1 - fcy) * br) / br_len;
                        side_a = 2U;
                        side_b = 1U;
                        frac_a = std::clamp(kHalf + sd, 0.0F, 1.0F);
                    } else if (in_b && in_l && bl_len > kAlphaEps) {
                        const float sd = ((fcx - ox0) * bb - (oy1 - fcy) * bl) / bl_len;
                        side_a = 2U;
                        side_b = 3U;
                        frac_a = std::clamp(kHalf + sd, 0.0F, 1.0F);
                    } else if (in_t) {
                        side_a = 0U;
                    } else if (in_r) {
                        side_a = 1U;
                    } else if (in_b) {
                        side_a = 2U;
                    } else if (in_l) {
                        side_a = 3U;
                    }
                    if (side_a >= 4U) continue;
                    const GravityCssColor ca = cmd.border_colors[side_a];
                    if (side_b >= 4U || frac_a >= 1.0F - kAlphaEps) {
                        if (ca.a > 0U) {
                            gravity::paint_internal::blend_pixel_scalar(
                                surface_pixel_ptr(surf, px, py), ca, edge_cov);
                        }
                    } else if (frac_a <= kAlphaEps) {
                        const GravityCssColor cb = cmd.border_colors[side_b];
                        if (cb.a > 0U) {
                            gravity::paint_internal::blend_pixel_scalar(
                                surface_pixel_ptr(surf, px, py), cb, edge_cov);
                        }
                    } else {
                        const GravityCssColor cb = cmd.border_colors[side_b];
                        const float wa = frac_a * static_cast<float>(ca.a);
                        const float wb = (1.0F - frac_a) * static_cast<float>(cb.a);
                        const float sum_a = wa + wb;
                        if (sum_a > kHalf) {
                            const long ch_max = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
                            const GravityCssColor mix{
                                static_cast<uint8_t>(std::clamp(std::lround((ca.r * wa + cb.r * wb) / sum_a), 0L, ch_max)),
                                static_cast<uint8_t>(std::clamp(std::lround((ca.g * wa + cb.g * wb) / sum_a), 0L, ch_max)),
                                static_cast<uint8_t>(std::clamp(std::lround((ca.b * wa + cb.b * wb) / sum_a), 0L, ch_max)),
                                static_cast<uint8_t>(std::clamp(std::lround(sum_a), 0L, ch_max))};
                            gravity::paint_internal::blend_pixel_scalar(
                                surface_pixel_ptr(surf, px, py), mix, edge_cov);
                        }
                    }
                }
            }
            return;
        }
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
    auto is_exact_int_up = [](float ratio) noexcept -> bool {
        return ratio >= 1.0F - kDetEps && std::fabs(ratio - std::round(ratio)) <= kDetEps;
    };
    const float sx_ratio = cmd.rect.width / static_cast<float>(cmd.image_width);
    const float sy_ratio = cmd.rect.height / static_cast<float>(cmd.image_height);
    const bool exact_int_upscale =
        is_exact_int_up(sx_ratio) && is_exact_int_up(sy_ratio) &&
        (sx_ratio >= 2.0F - kDetEps || sy_ratio >= 2.0F - kDetEps);
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float fcx = static_cast<float>(px) + kHalf;
            const float fcy = static_cast<float>(py) + kHalf;
            const float clip_cov = pixel_box_coverage(fcx, fcy, cmd.rect, cmd.radii, has_radius) *
                                   eval_clip_mask(fcx, fcy, clip_mask);
            if (clip_cov <= kAlphaEps) continue;

            auto sample = [&](uint32_t x, uint32_t y) -> const uint8_t* {
                return cmd.image_rgba +
                       (static_cast<size_t>(y) * cmd.image_width + static_cast<size_t>(x)) *
                           kRgbaBytesPerPixel;
            };
            if (exact_int_upscale) {
                const uint32_t tx = static_cast<uint32_t>(std::clamp(
                    std::floor(((fcx - cmd.rect.x) / cmd.rect.width) * static_cast<float>(cmd.image_width)),
                    0.0F, static_cast<float>(cmd.image_width - 1U)));
                const uint32_t ty = static_cast<uint32_t>(std::clamp(
                    std::floor(((fcy - cmd.rect.y) / cmd.rect.height) * static_cast<float>(cmd.image_height)),
                    0.0F, static_cast<float>(cmd.image_height - 1U)));
                const uint8_t* sp = sample(tx, ty);
                gravity::paint_internal::blend_pixel_scalar(
                    surface_pixel_ptr(surf, px, py), GravityCssColor{sp[0], sp[1], sp[2], sp[3]}, clip_cov);
                continue;
            }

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

/* CSS Backgrounds 3 §6: 9-slice border-image rasterizer (RGBA image & CSS gradient sources). */
GravityRect compute_border_image_area(const GravityPaintCommand& cmd) noexcept {
    const float bw[4]{cmd.border_widths.top, cmd.border_widths.right,
                      cmd.border_widths.bottom, cmd.border_widths.left};
    float out[4]{0.0F, 0.0F, 0.0F, 0.0F};
    for (size_t i = 0U; i < 4U; ++i) {
        if (cmd.border_image.outset[i].unit == GRAVITY_LEN_PX) {
            out[i] = std::max(0.0F, cmd.border_image.outset[i].value);
        } else {
            out[i] = std::max(0.0F, cmd.border_image.outset_mult[i] * bw[i]);
        }
    }
    return GravityRect{
        cmd.rect.x - out[3],
        cmd.rect.y - out[0],
        std::max(0.0F, cmd.rect.width + out[3] + out[1]),
        std::max(0.0F, cmd.rect.height + out[0] + out[2])};
}

void draw_border_image_9slice(const PixelSurface& surf,
                              const GravityPaintCommand& cmd,
                              const GravityRect& scissor,
                              bool use_simd,
                              const ClipMaskView* clip_mask = nullptr) noexcept {
    const GravityCssBorderImage& bi = cmd.border_image;
    if (!bi.active || cmd.rect.width <= 0.0F || cmd.rect.height <= 0.0F) return;

    const GravityRect area = compute_border_image_area(cmd);
    if (area.width <= 0.0F || area.height <= 0.0F) return;

    const uint8_t* src_rgba = cmd.image_rgba;
    uint32_t src_w = cmd.image_width;
    uint32_t src_h = cmd.image_height;
    std::vector<uint8_t> grad_buf;
    if ((src_rgba == nullptr || src_w == 0U || src_h == 0U) &&
        bi.gradient.has_gradient && bi.gradient.stop_count >= 1U) {
        /* CSS Backgrounds 3 §6.2: gradient border-image concrete object size = border image area. */
        constexpr uint32_t kMaxGradBiDim = 1024U;
        src_w = std::clamp(static_cast<uint32_t>(std::ceil(area.width)), 1U, kMaxGradBiDim);
        src_h = std::clamp(static_cast<uint32_t>(std::ceil(area.height)), 1U, kMaxGradBiDim);
        grad_buf.assign(static_cast<size_t>(src_w) * static_cast<size_t>(src_h) * kRgbaBytesPerPixel, 0U);
        const GravityRect gtile{0.0F, 0.0F, static_cast<float>(src_w), static_cast<float>(src_h)};
        const GravityCssGradient rgrad = resolve_gradient_stops_for_tile(
            bi.gradient, GRAVITY_GRADIENT_LINEAR, kHalf * kPercentDivisor, kHalf * kPercentDivisor, gtile);
        for (uint32_t gy = 0U; gy < src_h; ++gy) {
            for (uint32_t gx = 0U; gx < src_w; ++gx) {
                const GravityCssColor col = eval_gradient_at(
                    rgrad, GRAVITY_GRADIENT_LINEAR, false, kHalf * kPercentDivisor, kHalf * kPercentDivisor,
                    gtile, static_cast<float>(gx) + kHalf, static_cast<float>(gy) + kHalf);
                const size_t oi = (static_cast<size_t>(gy) * src_w + gx) * kRgbaBytesPerPixel;
                grad_buf[oi + 0U] = col.r;
                grad_buf[oi + 1U] = col.g;
                grad_buf[oi + 2U] = col.b;
                grad_buf[oi + 3U] = col.a;
            }
        }
        src_rgba = grad_buf.data();
    }
    if (src_rgba == nullptr || src_w == 0U || src_h == 0U) return;

    const float fsw = static_cast<float>(src_w);
    const float fsh = static_cast<float>(src_h);
    float sl[4]{0.0F, 0.0F, 0.0F, 0.0F};
    for (size_t i = 0U; i < 4U; ++i) {
        const float dim = (i == 0U || i == 2U) ? fsh : fsw;
        const float raw = bi.slice_is_pct[i] ? ((bi.slice[i] / kPercentDivisor) * dim) : bi.slice[i];
        sl[i] = std::clamp(raw, 0.0F, dim);
    }

    const float bw_in[4]{cmd.border_widths.top, cmd.border_widths.right,
                         cmd.border_widths.bottom, cmd.border_widths.left};
    float dw[4]{0.0F, 0.0F, 0.0F, 0.0F};
    for (size_t i = 0U; i < 4U; ++i) {
        const float area_dim = (i == 0U || i == 2U) ? area.height : area.width;
        if (bi.width[i].unit == GRAVITY_LEN_PX) {
            dw[i] = std::max(0.0F, bi.width[i].value);
        } else if (bi.width[i].unit == GRAVITY_LEN_PERCENT) {
            dw[i] = std::max(0.0F, (bi.width[i].value / kPercentDivisor) * area_dim);
        } else if (bi.width[i].unit == GRAVITY_LEN_AUTO) {
            dw[i] = (sl[i] > 0.0F) ? sl[i] : bw_in[i];
        } else {
            dw[i] = std::max(0.0F, bi.width_mult[i] * bw_in[i]);
        }
    }
    /* CSS Backgrounds 3 §6.3: overlap scale-down if opposing border-image-widths exceed area. */
    float w_scale = 1.0F;
    if (dw[3] + dw[1] > area.width && (dw[3] + dw[1]) > kAlphaEps) {
        w_scale = std::min(w_scale, area.width / (dw[3] + dw[1]));
    }
    if (dw[0] + dw[2] > area.height && (dw[0] + dw[2]) > kAlphaEps) {
        w_scale = std::min(w_scale, area.height / (dw[0] + dw[2]));
    }
    for (float& v : dw) v *= w_scale;

    const float sx_b[4]{0.0F, sl[3], std::max(sl[3], fsw - sl[1]), fsw};
    const float sy_b[4]{0.0F, sl[0], std::max(sl[0], fsh - sl[2]), fsh};
    const float dx_b[4]{area.x, area.x + dw[3], area.x + area.width - dw[1], area.x + area.width};
    const float dy_b[4]{area.y, area.y + dw[0], area.y + area.height - dw[2], area.y + area.height};

    auto sample_src = [&](float u, float v,
                          float min_u, float max_u,
                          float min_v, float max_v) noexcept -> GravityCssColor {
        const float cu = std::clamp(u - kHalf, min_u, max_u);
        const float cv = std::clamp(v - kHalf, min_v, max_v);
        const uint32_t x0 = static_cast<uint32_t>(std::floor(cu));
        const uint32_t y0 = static_cast<uint32_t>(std::floor(cv));
        const uint32_t x1 = std::min(static_cast<uint32_t>(std::floor(max_u)), x0 + 1U);
        const uint32_t y1 = std::min(static_cast<uint32_t>(std::floor(max_v)), y0 + 1U);
        const float fx = cu - static_cast<float>(x0);
        const float fy = cv - static_cast<float>(y0);
        auto ptr = [&](uint32_t x, uint32_t y) noexcept {
            return src_rgba + (static_cast<size_t>(y) * src_w + x) * kRgbaBytesPerPixel;
        };
        const uint8_t* p00 = ptr(x0, y0);
        if (fx <= kAlphaEps && fy <= kAlphaEps) return GravityCssColor{p00[0], p00[1], p00[2], p00[3]};
        const uint8_t* p10 = ptr(x1, y0);
        const uint8_t* p01 = ptr(x0, y1);
        const uint8_t* p11 = ptr(x1, y1);
        const float w00 = (1.0F - fx) * (1.0F - fy);
        const float w10 = fx * (1.0F - fy);
        const float w01 = (1.0F - fx) * fy;
        const float w11 = fx * fy;
        const float a00 = p00[3] * w00, a10 = p10[3] * w10, a01 = p01[3] * w01, a11 = p11[3] * w11;
        const float oa = a00 + a10 + a01 + a11;
        if (oa <= kAlphaEps) return GravityCssColor{};
        const float ia = 1.0F / oa;
        const long mx = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
        return GravityCssColor{
            static_cast<uint8_t>(std::clamp(std::lround((p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11) * ia), 0L, mx)),
            static_cast<uint8_t>(std::clamp(std::lround((p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11) * ia), 0L, mx)),
            static_cast<uint8_t>(std::clamp(std::lround((p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11) * ia), 0L, mx)),
            static_cast<uint8_t>(std::clamp(std::lround(oa), 0L, mx))};
    };

    auto map_slice_axis = [](float rel,
                             float dst_len,
                             float src_len,
                             float tile_len,
                             GravityCssBorderImageRepeat rep,
                             float& out_src_off) noexcept -> bool {
        if (dst_len <= kAlphaEps || src_len <= kAlphaEps) return false;
        if (rep == GRAVITY_BORDER_IMAGE_REPEAT_STRETCH || tile_len <= kAlphaEps) {
            out_src_off = (rel / dst_len) * src_len;
            return true;
        }
        if (rep == GRAVITY_BORDER_IMAGE_REPEAT_ROUND) {
            const float n = std::max(1.0F, std::round(dst_len / tile_len));
            const float t = dst_len / n;
            float m = std::fmod(rel, t);
            if (m < 0.0F) m += t;
            out_src_off = (m / t) * src_len;
            return true;
        }
        if (rep == GRAVITY_BORDER_IMAGE_REPEAT_SPACE) {
            const float n = std::floor(dst_len / tile_len);
            if (n < 1.0F) return false;
            const float gap = (dst_len - n * tile_len) / (n + 1.0F);
            const float stride = tile_len + gap;
            const float shifted = rel - gap;
            if (shifted < 0.0F) return false;
            const float idx = std::floor(shifted / stride);
            if (idx >= n) return false;
            const float local = shifted - idx * stride;
            if (local >= tile_len) return false;
            out_src_off = (local / tile_len) * src_len;
            return true;
        }
        /* CSS Backgrounds 3 §6.5: REPEAT tiles centered inside edge cell. */
        const float start = (dst_len - tile_len) * kHalf;
        float m = std::fmod(rel - start, tile_len);
        if (m < 0.0F) m += tile_len;
        out_src_off = (m / tile_len) * src_len;
        return true;
    };

    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    std::array<uint8_t, kTileStackBufferBytes> span_rgba{};

    for (size_t cell_y = 0U; cell_y < 3U; ++cell_y) {
        for (size_t cell_x = 0U; cell_x < 3U; ++cell_x) {
            if (cell_x == 1U && cell_y == 1U && !bi.slice_fill) continue;
            const float sw_c = sx_b[cell_x + 1U] - sx_b[cell_x];
            const float sh_c = sy_b[cell_y + 1U] - sy_b[cell_y];
            const float dw_c = dx_b[cell_x + 1U] - dx_b[cell_x];
            const float dh_c = dy_b[cell_y + 1U] - dy_b[cell_y];
            if (sw_c <= kAlphaEps || sh_c <= kAlphaEps || dw_c <= kAlphaEps || dh_c <= kAlphaEps) continue;

            const GravityRect cell_r{dx_b[cell_x], dy_b[cell_y], dw_c, dh_c};
            int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
            if (!compute_clipped_bounds(surf, cell_r, scissor, ix0, iy0, ix1, iy1)) continue;

            const GravityCssBorderImageRepeat rx =
                (cell_x == 1U) ? bi.repeat_x : GRAVITY_BORDER_IMAGE_REPEAT_STRETCH;
            const GravityCssBorderImageRepeat ry =
                (cell_y == 1U) ? bi.repeat_y : GRAVITY_BORDER_IMAGE_REPEAT_STRETCH;
            const float tile_w = (cell_x == 1U && sh_c > kAlphaEps) ? (sw_c * (dh_c / sh_c)) : dw_c;
            const float tile_h = (cell_y == 1U && sw_c > kAlphaEps) ? (sh_c * (dw_c / sw_c)) : dh_c;

            const float min_su = std::clamp(std::floor(sx_b[cell_x]), 0.0F, fsw - 1.0F);
            const float max_su = std::clamp(std::max(min_su, std::ceil(sx_b[cell_x + 1U]) - 1.0F), min_su, fsw - 1.0F);
            const float min_sv = std::clamp(std::floor(sy_b[cell_y]), 0.0F, fsh - 1.0F);
            const float max_sv = std::clamp(std::max(min_sv, std::ceil(sy_b[cell_y + 1U]) - 1.0F), min_sv, fsh - 1.0F);

            for (int py = iy0; py < iy1; ++py) {
                const float fcy = static_cast<float>(py) + kHalf;
                if (fcy < cell_r.y || fcy >= cell_r.y + cell_r.height) continue;
                float sv_off = 0.0F;
                if (!map_slice_axis(fcy - cell_r.y, dh_c, sh_c, tile_h, ry, sv_off)) continue;
                const float sv = sy_b[cell_y] + sv_off;

                int cur_x = ix0;
                while (cur_x < ix1) {
                    const int chunk = std::min(ix1 - cur_x, kTileSize);
                    if (!has_clip_mask) {
                        for (int k = 0; k < chunk; ++k) {
                            const float fcx = static_cast<float>(cur_x + k) + kHalf;
                            GravityCssColor col{};
                            float su_off = 0.0F;
                            if (fcx >= cell_r.x && fcx < cell_r.x + cell_r.width &&
                                map_slice_axis(fcx - cell_r.x, dw_c, sw_c, tile_w, rx, su_off)) {
                                col = sample_src(sx_b[cell_x] + su_off, sv, min_su, max_su, min_sv, max_sv);
                            }
                            const size_t oi = static_cast<size_t>(k) * kRgbaBytesPerPixel;
                            span_rgba[oi + 0U] = col.r;
                            span_rgba[oi + 1U] = col.g;
                            span_rgba[oi + 2U] = col.b;
                            span_rgba[oi + 3U] = col.a;
                        }
                        dispatch_blend_rgba_span(surface_pixel_ptr(surf, cur_x, py), span_rgba.data(),
                                                 static_cast<size_t>(chunk), 1.0F, use_simd);
                    } else {
                        for (int k = 0; k < chunk; ++k) {
                            const float fcx = static_cast<float>(cur_x + k) + kHalf;
                            if (fcx < cell_r.x || fcx >= cell_r.x + cell_r.width) continue;
                            const float cov = eval_clip_mask(fcx, fcy, clip_mask);
                            if (cov <= kAlphaEps) continue;
                            float su_off = 0.0F;
                            if (!map_slice_axis(fcx - cell_r.x, dw_c, sw_c, tile_w, rx, su_off)) continue;
                            const GravityCssColor col =
                                sample_src(sx_b[cell_x] + su_off, sv, min_su, max_su, min_sv, max_sv);
                            gravity::paint_internal::blend_pixel_scalar(
                                surface_pixel_ptr(surf, cur_x + k, py), col, cov);
                        }
                    }
                    cur_x += chunk;
                }
            }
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
        (opts->glyph_port.rasterize_shaped_run_subpixel != nullptr ||
         opts->glyph_port.rasterize_shaped_run_family != nullptr ||
         opts->glyph_port.rasterize_shaped_run != nullptr)) {
        const GravityShapedGlyph* shaped = nullptr;
        size_t shaped_count = 0U;
        void* run_tok = nullptr;
        const bool use_subpixel =
            (opts->enable_subpixel_glyphs &&
             opts->glyph_port.rasterize_shaped_run_subpixel != nullptr);
        const bool shaped_ok =
            use_subpixel
                ? opts->glyph_port.rasterize_shaped_run_subpixel(
                      cmd.text.data, cmd.text.length, fs, cmd.font_weight, cmd.direction,
                      cmd.font_family.data, cmd.font_family.length, cmd.font_italic,
                      cursor_x, &shaped, &shaped_count, &run_tok, opts->glyph_port.user_ctx)
                : ((opts->glyph_port.rasterize_shaped_run_family != nullptr)
                       ? opts->glyph_port.rasterize_shaped_run_family(
                             cmd.text.data, cmd.text.length, fs, cmd.font_weight, cmd.direction,
                             cmd.font_family.data, cmd.font_family.length, cmd.font_italic,
                             &shaped, &shaped_count, &run_tok, opts->glyph_port.user_ctx)
                       : opts->glyph_port.rasterize_shaped_run(
                             cmd.text.data, cmd.text.length, fs, cmd.font_weight, cmd.direction,
                             &shaped, &shaped_count, &run_tok, opts->glyph_port.user_ctx));
        if (shaped_ok) {
            float last_base_x = cursor_x;
            for (size_t gi = 0U; gi < shaped_count; ++gi) {
                const GravityShapedGlyph& sg = shaped[gi];
                const float draw_x = (sg.is_mark && gi > 0U) ? last_base_x : cursor_x;
                if (sg.alpha_coverage != nullptr && sg.width > 0U && sg.height > 0U) {
                    PreparedGlyphQuad q{};
                    /* 4-phase subpixel path decomposes exact_x = floor(draw_x) + carry_px + phase/4.
                       Baseline uses floor() paired with font_ttf_raster::compute_rasterizer_baseline_adj_px
                       to preserve exact Blink half-leading parity on both even and odd line heights. */
                    constexpr float kBaselineFloorEps = 1.0e-4F;
                    q.gx = (use_subpixel ? std::floor(draw_x) : std::round(draw_x)) +
                           static_cast<float>(sg.bearing_x);
                    q.gy = std::floor(baseline_y + kBaselineFloorEps) - static_cast<float>(sg.bearing_y);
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
                               GravityCssBlendMode blend_mode = GRAVITY_BLEND_NORMAL,
                               const ClipMaskView* clip_mask = nullptr) noexcept {
    if (opacity <= 0.0F) return;
    const GravityRect src_rect{
        static_cast<float>(src.origin_x), static_cast<float>(src.origin_y),
        static_cast<float>(src.width), static_cast<float>(src.height)};
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    if (!compute_clipped_bounds(dst, src_rect, clip, ix0, iy0, ix1, iy1)) return;
    const bool has_mask = (clip_mask != nullptr && !clip_mask->empty());
    if (blend_mode == GRAVITY_BLEND_NORMAL && !has_mask) {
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
        const float fcy = static_cast<float>(py) + kHalf;
        for (int px = ix0; px < ix1; ++px) {
            const uint8_t* sp = surface_pixel_ptr(src, px, py);
            float cov = op;
            if (has_mask) {
                cov *= eval_clip_mask(static_cast<float>(px) + kHalf, fcy, clip_mask);
                if (cov <= kAlphaEps) continue;
            }
            if (blend_mode == GRAVITY_BLEND_NORMAL) {
                if (sp[3] == 0U) continue;
                const GravityCssColor col{sp[0], sp[1], sp[2], sp[3]};
                gravity::paint_internal::blend_pixel_scalar(surface_pixel_ptr(dst, px, py), col, cov);
                continue;
            }
            const float a_s = (static_cast<float>(sp[3]) / max_c) * cov;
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

    const bool has_img_mask = (fx_cmd.has_mask && fx_cmd.mask_rgba != nullptr &&
                               fx_cmd.mask_width > 0U && fx_cmd.mask_height > 0U &&
                               fx_cmd.rect.width > 0.0F && fx_cmd.rect.height > 0.0F);
    const bool has_grad_mask = (fx_cmd.has_mask && fx_cmd.mask_gradient.has_gradient &&
                                fx_cmd.mask_gradient.stop_count >= 1U &&
                                fx_cmd.rect.width > 0.0F && fx_cmd.rect.height > 0.0F);
    if (has_img_mask || has_grad_mask) {
        /* CSS Masking 1 §7: mask-size, mask-position, mask-repeat (2-axis + round/space),
           mask-origin, mask-clip (incl. no-clip), mask-mode (alpha/luminance), mask-composite. */
        const bool mask_no_clip = (fx_cmd.has_mask_clip && fx_cmd.mask_clip == GRAVITY_BOX_AREA_NO_CLIP);
        GravityRect clip_r = fx_cmd.rect;
        if (!mask_no_clip) {
            const float cl_w = fx_cmd.border_widths.right - fx_cmd.border_widths.left;
            const float cl_h = fx_cmd.border_widths.bottom - fx_cmd.border_widths.top;
            if (cl_w > kAlphaEps && cl_h > kAlphaEps) {
                clip_r = GravityRect{fx_cmd.border_widths.left, fx_cmd.border_widths.top, cl_w, cl_h};
            }
        }
        const bool is_luminance = (fx_cmd.mask_mode == GRAVITY_MASK_MODE_LUMINANCE);
        constexpr uint32_t kChanMax = static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX);

        auto resolve_mask_repeat_axes = [&](GravityCssBgRepeatAxis& out_rx,
                                            GravityCssBgRepeatAxis& out_ry) noexcept {
            if (fx_cmd.bg_repeat_x != GRAVITY_BG_REPEAT_AXIS_INHERIT ||
                fx_cmd.bg_repeat_y != GRAVITY_BG_REPEAT_AXIS_INHERIT) {
                out_rx = (fx_cmd.bg_repeat_x != GRAVITY_BG_REPEAT_AXIS_INHERIT)
                             ? fx_cmd.bg_repeat_x
                             : GRAVITY_BG_REPEAT_AXIS_REPEAT;
                out_ry = (fx_cmd.bg_repeat_y != GRAVITY_BG_REPEAT_AXIS_INHERIT)
                             ? fx_cmd.bg_repeat_y
                             : GRAVITY_BG_REPEAT_AXIS_REPEAT;
                return;
            }
            switch (fx_cmd.mask_repeat) {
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
        };

        auto compose_mask_alpha = [&](float s, float d) noexcept -> float {
            switch (fx_cmd.mask_composite) {
                case GRAVITY_MASK_COMPOSITE_SUBTRACT: return s * (1.0F - d);
                case GRAVITY_MASK_COMPOSITE_INTERSECT: return s * d;
                case GRAVITY_MASK_COMPOSITE_EXCLUDE: return s * (1.0F - d) + d * (1.0F - s);
                case GRAVITY_MASK_COMPOSITE_ADD:
                default: return s + d * (1.0F - s);
            }
        };

        constexpr float kMaskDimEps = 1.0e-5F;
        const float nat_w = has_img_mask ? static_cast<float>(fx_cmd.mask_width) : fx_cmd.rect.width;
        const float nat_h = has_img_mask ? static_cast<float>(fx_cmd.mask_height) : fx_cmd.rect.height;
        const float nat_ratio = nat_w / std::max(kMaskDimEps, nat_h);
        /* CSS Masking 1 §7.8: mask-size: auto uses intrinsic dimensions for images, positioning area for gradients. */
        float draw_w = nat_w;
        float draw_h = nat_h;
        bool w_was_auto = true;
        bool h_was_auto = true;
        bool mask_empty = false;
        if (fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_CONTAIN ||
            fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_COVER) {
            const float sx = fx_cmd.rect.width / std::max(kMaskDimEps, nat_w);
            const float sy = fx_cmd.rect.height / std::max(kMaskDimEps, nat_h);
            const float s = (fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_CONTAIN)
                                ? std::min(sx, sy)
                                : std::max(sx, sy);
            draw_w = std::max(0.0F, nat_w * s);
            draw_h = std::max(0.0F, nat_h * s);
            w_was_auto = false;
            h_was_auto = false;
        } else if (fx_cmd.mask_size_kind == GRAVITY_BG_SIZE_EXPLICIT) {
            auto eval_mdim = [](GravityCssLength len, float basis, bool& is_auto) noexcept -> float {
                if (len.unit == GRAVITY_LEN_PX) { is_auto = false; return std::max(0.0F, len.value); }
                if (len.unit == GRAVITY_LEN_PERCENT) { is_auto = false; return std::max(0.0F, (len.value / kPercentDivisor) * basis); }
                if (len.unit == GRAVITY_LEN_CALC) { is_auto = false; return std::max(0.0F, len.value + (len.percent / kPercentDivisor) * basis); }
                is_auto = true;
                return 0.0F;
            };
            const float rw = eval_mdim(fx_cmd.mask_size_w, fx_cmd.rect.width, w_was_auto);
            const float rh = eval_mdim(fx_cmd.mask_size_h, fx_cmd.rect.height, h_was_auto);
            if ((!w_was_auto && rw <= 0.0F) || (!h_was_auto && rh <= 0.0F)) {
                mask_empty = true;
            } else if (!w_was_auto && !h_was_auto) {
                draw_w = rw;
                draw_h = rh;
            } else if (!w_was_auto && h_was_auto) {
                draw_w = rw;
                draw_h = has_img_mask ? (rw / nat_ratio) : fx_cmd.rect.height;
            } else if (w_was_auto && !h_was_auto) {
                draw_h = rh;
                draw_w = has_img_mask ? (rh * nat_ratio) : fx_cmd.rect.width;
            }
        }

        GravityCssBgRepeatAxis mrx{}, mry{};
        resolve_mask_repeat_axes(mrx, mry);
        if (!mask_empty && draw_w > kAlphaEps && draw_h > kAlphaEps) {
            const bool round_x = (mrx == GRAVITY_BG_REPEAT_AXIS_ROUND && fx_cmd.rect.width > 0.0F);
            const bool round_y = (mry == GRAVITY_BG_REPEAT_AXIS_ROUND && fx_cmd.rect.height > 0.0F);
            if (round_x && round_y) {
                draw_w = fx_cmd.rect.width / std::max(1.0F, std::round(fx_cmd.rect.width / draw_w));
                draw_h = fx_cmd.rect.height / std::max(1.0F, std::round(fx_cmd.rect.height / draw_h));
            } else if (round_x) {
                const float nw = fx_cmd.rect.width / std::max(1.0F, std::round(fx_cmd.rect.width / draw_w));
                if (h_was_auto && has_img_mask) draw_h = nw / nat_ratio;
                draw_w = nw;
            } else if (round_y) {
                const float nh = fx_cmd.rect.height / std::max(1.0F, std::round(fx_cmd.rect.height / draw_h));
                if (w_was_auto && has_img_mask) draw_w = nh * nat_ratio;
                draw_h = nh;
            }
        }

        float ox = fx_cmd.mask_pos_x_is_px
                       ? fx_cmd.mask_pos_x_px
                       : ((fx_cmd.mask_pos_x_pct / kPercentDivisor) * (fx_cmd.rect.width - draw_w) +
                          fx_cmd.mask_pos_x_px);
        float oy = fx_cmd.mask_pos_y_is_px
                       ? fx_cmd.mask_pos_y_px
                       : ((fx_cmd.mask_pos_y_pct / kPercentDivisor) * (fx_cmd.rect.height - draw_h) +
                          fx_cmd.mask_pos_y_px);
        float stride_x = draw_w;
        float stride_y = draw_h;
        bool rep_x = (mrx == GRAVITY_BG_REPEAT_AXIS_REPEAT || mrx == GRAVITY_BG_REPEAT_AXIS_ROUND);
        bool rep_y = (mry == GRAVITY_BG_REPEAT_AXIS_REPEAT || mry == GRAVITY_BG_REPEAT_AXIS_ROUND);
        if (!mask_empty && draw_w > kAlphaEps && mrx == GRAVITY_BG_REPEAT_AXIS_SPACE) {
            const float nx = std::floor(fx_cmd.rect.width / draw_w);
            if (nx >= 2.0F) {
                stride_x = draw_w + (fx_cmd.rect.width - nx * draw_w) / (nx - 1.0F);
                ox = 0.0F;
                rep_x = true;
            } else if (nx < 1.0F) {
                ox = 0.0F;
                rep_x = false;
            } else {
                rep_x = false;
            }
        }
        if (!mask_empty && draw_h > kAlphaEps && mry == GRAVITY_BG_REPEAT_AXIS_SPACE) {
            const float ny = std::floor(fx_cmd.rect.height / draw_h);
            if (ny >= 2.0F) {
                stride_y = draw_h + (fx_cmd.rect.height - ny * draw_h) / (ny - 1.0F);
                oy = 0.0F;
                rep_y = true;
            } else if (ny < 1.0F) {
                oy = 0.0F;
                rep_y = false;
            } else {
                rep_y = false;
            }
        }

        const float inv_w = (draw_w > kAlphaEps) ? (nat_w / draw_w) : 0.0F;
        const float inv_h = (draw_h > kAlphaEps) ? (nat_h / draw_h) : 0.0F;
        const GravityRect grad_tile{0.0F, 0.0F, std::max(1.0F, draw_w), std::max(1.0F, draw_h)};
        const GravityCssGradient resolved_mask =
            has_grad_mask ? resolve_gradient_stops_for_tile(
                                fx_cmd.mask_gradient, GRAVITY_GRADIENT_LINEAR,
                                kHalf * kPercentDivisor, kHalf * kPercentDivisor, grad_tile)
                          : GravityCssGradient{};

        auto sample_img_mask01 = [&](float lx, float ly) noexcept -> float {
            const float u = std::clamp(lx * inv_w - kHalf, 0.0F, nat_w - 1.0F);
            const float v = std::clamp(ly * inv_h - kHalf, 0.0F, nat_h - 1.0F);
            const uint32_t mx0 = static_cast<uint32_t>(std::floor(u));
            const uint32_t my0 = static_cast<uint32_t>(std::floor(v));
            const uint32_t mx1 = std::min<uint32_t>(fx_cmd.mask_width - 1U, mx0 + 1U);
            const uint32_t my1 = std::min<uint32_t>(fx_cmd.mask_height - 1U, my0 + 1U);
            const float ffx = u - static_cast<float>(mx0);
            const float ffy = v - static_cast<float>(my0);
            auto tex_val = [&](uint32_t tx, uint32_t ty) noexcept -> float {
                const uint8_t* tp = fx_cmd.mask_rgba +
                                    (static_cast<size_t>(ty) * fx_cmd.mask_width + tx) * kRgbaBytesPerPixel;
                const float a = static_cast<float>(tp[3]) / max_c;
                if (!is_luminance) return a;
                const float lum = (kMaskLumR * static_cast<float>(tp[0]) +
                                   kMaskLumG * static_cast<float>(tp[1]) +
                                   kMaskLumB * static_cast<float>(tp[2])) / max_c;
                return lum * a;
            };
            return tex_val(mx0, my0) * (1.0F - ffx) * (1.0F - ffy) +
                   tex_val(mx1, my0) * ffx * (1.0F - ffy) +
                   tex_val(mx0, my1) * (1.0F - ffx) * ffy +
                   tex_val(mx1, my1) * ffx * ffy;
        };

        auto sample_grad_mask01 = [&](float lx, float ly) noexcept -> float {
            const GravityCssColor mc = eval_gradient_at(
                resolved_mask, GRAVITY_GRADIENT_LINEAR, false, kHalf * kPercentDivisor,
                kHalf * kPercentDivisor, grad_tile, lx, ly);
            const float a = static_cast<float>(mc.a) / max_c;
            if (!is_luminance) return a;
            const float lum = (kMaskLumR * static_cast<float>(mc.r) +
                               kMaskLumG * static_cast<float>(mc.g) +
                               kMaskLumB * static_cast<float>(mc.b)) / max_c;
            return lum * a;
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
                if (mask_empty || draw_w <= kAlphaEps || draw_h <= kAlphaEps) {
                    p[3] = 0U;
                    continue;
                }
                if (!mask_no_clip &&
                    (fcx < clip_r.x || fcy < clip_r.y ||
                     fcx >= clip_r.x + clip_r.width || fcy >= clip_r.y + clip_r.height)) {
                    p[3] = 0U;
                    continue;
                }
                float lx = rx - ox;
                float ly = ry - oy;
                if (rep_x) {
                    lx = std::fmod(lx, stride_x);
                    if (lx < 0.0F) lx += stride_x;
                }
                if (lx < 0.0F || lx >= draw_w) {
                    p[3] = 0U;
                    continue;
                }
                if (rep_y) {
                    ly = std::fmod(ly, stride_y);
                    if (ly < 0.0F) ly += stride_y;
                }
                if (ly < 0.0F || ly >= draw_h) {
                    p[3] = 0U;
                    continue;
                }
                float m01 = 0.0F;
                if (has_img_mask && has_grad_mask) {
                    m01 = compose_mask_alpha(sample_img_mask01(lx, ly), sample_grad_mask01(lx, ly));
                } else if (has_img_mask) {
                    const float s = sample_img_mask01(lx, ly);
                    m01 = fx_cmd.gradient_repeating ? compose_mask_alpha(s, s) : s;
                } else {
                    const float s = sample_grad_mask01(lx, ly);
                    m01 = fx_cmd.gradient_repeating ? compose_mask_alpha(s, s) : s;
                }
                const uint32_t ma = static_cast<uint32_t>(
                    std::clamp(std::lround(m01 * max_c), 0L, static_cast<long>(kChanMax)));
                p[3] = static_cast<uint8_t>((static_cast<uint32_t>(p[3]) * ma + kChanMax / 2U) / kChanMax);
            }
        }
    }
}

struct ResampledImageEntry {
    const uint8_t* src_ptr = nullptr;
    uint32_t src_w = 0U;
    uint32_t src_h = 0U;
    uint32_t dst_w = 0U;
    uint32_t dst_h = 0U;
    GravityImageResampleFilter filter = GRAVITY_IMAGE_RESAMPLE_AUTO;
    std::vector<uint8_t> rgba;
};

struct PreparedCommand {
    GravityPaintCommand cmd{};
    GravityRect active_clip{};
    GravityRect bounds{};
    std::vector<uint32_t> clip_shape_indices;
    int32_t match_idx = -1;
    uint32_t text_idx = UINT32_MAX;
    uint32_t resampled_img_idx = UINT32_MAX;
    bool subtree_has_offscreen = false;
};

struct PreparedScene {
    std::vector<PreparedCommand> cmds;
    std::vector<ClipShape> clip_shapes;
    std::vector<PreparedTextRun> text_runs;
    std::vector<uint8_t> glyph_alpha_pool;
    std::vector<ResampledImageEntry> resampled_images;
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
            if (!cmd.gradient.has_gradient || cmd.gradient.stop_count < 1U) return GravityRect{};
            return intersect_rect(cmd.rect, active_clip);
        case GRAVITY_PAINT_BORDER_IMAGE:
            if (!cmd.border_image.active) return GravityRect{};
            return intersect_rect(compute_border_image_area(cmd), active_clip);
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
                                           float origin_off_y = 0.0F,
                                           bool include_parent_perspective = true) noexcept;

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
                if (cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                    /* Delimiter inside PUSH_LAYER_FX(GRAVITY_BOX_AREA_TEXT) separating background from glyph mask. */
                    break;
                }
                clip_stack.push_back(intersect_rect(clip_stack.back(), cmd.rect));
                if (cmd.bg_clip == GRAVITY_BOX_AREA_STROKE_BOX) {
                    const uint32_t sid = static_cast<uint32_t>(scene.clip_shapes.size());
                    ClipShape cs{};
                    cs.is_border_area = true;
                    cs.rect = cmd.rect;
                    cs.radii = cmd.radii;
                    cs.border_widths = cmd.border_widths;
                    for (size_t e = 0U; e < 4U; ++e) cs.border_styles[e] = cmd.border_styles[e];
                    scene.clip_shapes.push_back(cs);
                    shape_stack.emplace_back(true, sid);
                } else {
                    const bool has_r = (cmd.radii.top_left > 0.0F || cmd.radii.top_right > 0.0F ||
                                        cmd.radii.bottom_right > 0.0F || cmd.radii.bottom_left > 0.0F);
                    if (has_r) {
                        const uint32_t sid = static_cast<uint32_t>(scene.clip_shapes.size());
                        ClipShape cs{};
                        cs.rect = cmd.rect;
                        cs.radii = cmd.radii;
                        scene.clip_shapes.push_back(cs);
                        shape_stack.emplace_back(true, sid);
                    } else {
                        shape_stack.emplace_back(false, 0U);
                    }
                }
                break;
            }
            case GRAVITY_PAINT_POP_CLIP:
                if (cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                    break;
                }
                if (clip_stack.size() > 1U) {
                    clip_stack.pop_back();
                    if (!shape_stack.empty()) shape_stack.pop_back();
                }
                break;
            case GRAVITY_PAINT_PUSH_CLIP_PATH: {
                /* CSS Shapes / Masking 1: negative inset(), legacy clip: rect(-Npx,...), polygon/path can
                   extend outside reference box; preserve ancestor scissor and clip accurately via ClipShape. */
                bool can_clamp_to_ref = (cmd.clip_path.kind == GRAVITY_CLIP_PATH_BOX_ONLY);
                if (cmd.clip_path.kind == GRAVITY_CLIP_PATH_INSET &&
                    cmd.clip_path.point_count == kClipExtParamsTag) {
                    const float t = cmd.clip_path.poly_xy[0] * cmd.rect.height + cmd.clip_path.poly_xy[1];
                    const float ri = cmd.clip_path.poly_xy[2] * cmd.rect.width + cmd.clip_path.poly_xy[3];
                    const float b = cmd.clip_path.poly_xy[4] * cmd.rect.height + cmd.clip_path.poly_xy[5];
                    const float l = cmd.clip_path.poly_xy[6] * cmd.rect.width + cmd.clip_path.poly_xy[7];
                    can_clamp_to_ref = (t >= 0.0F && ri >= 0.0F && b >= 0.0F && l >= 0.0F);
                }
                clip_stack.push_back(can_clamp_to_ref ? intersect_rect(clip_stack.back(), cmd.rect)
                                                      : clip_stack.back());
                if (cmd.clip_path.kind != GRAVITY_CLIP_PATH_NONE) {
                    const uint32_t sid = static_cast<uint32_t>(scene.clip_shapes.size());
                    ClipShape cs{};
                    cs.is_clip_path = true;
                    cs.rect = cmd.rect;
                    cs.radii = cmd.radii;
                    cs.clip_path = cmd.clip_path;
                    scene.clip_shapes.push_back(cs);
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
                /* CSS Filter Effects 1 §2 / Masking 1: defer ancestor clip-path/shape masks until POP_LAYER_FX
                   so filters (blur/drop-shadow) see full pre-clip content and clip-path clips the filtered result. */
                if (cmd.bg_clip != GRAVITY_BOX_AREA_TEXT) {
                    saved_clips.push_back(clip_stack);
                    saved_shapes.push_back(shape_stack);
                    shape_stack.clear();
                }
                break;
            case GRAVITY_PAINT_POP_LAYER_FX:
                if (!layer_stack.empty() && layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_LAYER_FX) {
                    const size_t pidx = layer_stack.back().push_idx;
                    layer_stack.pop_back();
                    if (scene.cmds[pidx].cmd.bg_clip != GRAVITY_BOX_AREA_TEXT &&
                        !saved_clips.empty() && !saved_shapes.empty()) {
                        clip_stack = std::move(saved_clips.back());
                        shape_stack = std::move(saved_shapes.back());
                        saved_clips.pop_back();
                        saved_shapes.pop_back();
                        pc.active_clip = clip_stack.back();
                        pc.clip_shape_indices.clear();
                        for (const auto& se : shape_stack) {
                            if (se.first) pc.clip_shape_indices.push_back(se.second);
                        }
                    }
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
            case GRAVITY_PAINT_PUSH_PRESERVE_3D: {
                for (const LayerEntry& le : layer_stack) {
                    scene.cmds[le.push_idx].subtree_has_offscreen = true;
                }
                layer_stack.push_back(LayerEntry{GRAVITY_PAINT_PUSH_PRESERVE_3D, i});
                saved_clips.push_back(clip_stack);
                saved_shapes.push_back(shape_stack);
                /* CSS Transforms 2 §6: keep local-space planes unclipped by ancestor viewport/shapes until
                   3D projection completes at POP_PRESERVE_3D. */
                constexpr float kP3DLocalClipOrigin = -4096.0F;
                constexpr float kP3DLocalClipSpan = 8192.0F;
                clip_stack = {GravityRect{kP3DLocalClipOrigin, kP3DLocalClipOrigin,
                                          kP3DLocalClipSpan, kP3DLocalClipSpan}};
                shape_stack.clear();
                break;
            }
            case GRAVITY_PAINT_POP_PRESERVE_3D:
                if (!layer_stack.empty() && layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_PRESERVE_3D) {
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
                    pc.clip_shape_indices.clear();
                    for (const auto& se : shape_stack) {
                        if (se.first) pc.clip_shape_indices.push_back(se.second);
                    }
                    scene.cmds[pidx].match_idx = static_cast<int32_t>(i);
                    pc.match_idx = static_cast<int32_t>(pidx);
                    if (!layer_stack.empty() &&
                        scene.cmds[pidx].bounds.width > 0.0F && scene.cmds[pidx].bounds.height > 0.0F) {
                        const GravityRect p3d_prop =
                            (layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_TRANSFORM ||
                             layer_stack.back().push_kind == GRAVITY_PAINT_PUSH_PRESERVE_3D)
                                ? intersect_rect(scene.cmds[pidx].bounds, pc.active_clip)
                                : intersect_rect(base_clip, pc.active_clip);
                        scene.cmds[layer_stack.back().push_idx].bounds =
                            union_rect(scene.cmds[layer_stack.back().push_idx].bounds, p3d_prop);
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
                {
                    constexpr float kMaxRelaxedClipDim = 4096.0F;
                    const float det_s = std::fabs(cmd.transform.a * cmd.transform.d -
                                                  cmd.transform.b * cmd.transform.c);
                    const GravityRect& cur_c = clip_stack.back();
                    const bool extends_outside_clip =
                        (cmd.rect.x < cur_c.x || cmd.rect.y < cur_c.y ||
                         cmd.rect.x + cmd.rect.width > cur_c.x + cur_c.width ||
                         cmd.rect.y + cmd.rect.height > cur_c.y + cur_c.height);
                    const bool relax_for_scale = (!cmd.transform_3d.has_3d && det_s > kDetEps && det_s < 1.0F);
                    const bool relax_for_3d =
                        (cmd.transform_3d.has_3d || cmd.transform_3d.child_perspective_px > 0.0F);
                    if ((relax_for_scale || relax_for_3d || extends_outside_clip) &&
                        cmd.rect.width > 0.0F && cmd.rect.height > 0.0F &&
                        cmd.rect.width <= kMaxRelaxedClipDim && cmd.rect.height <= kMaxRelaxedClipDim) {
                        clip_stack = {union_rect(cur_c, cmd.rect)};
                        shape_stack.clear();
                    } else if (!shape_stack.empty()) {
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
                    pc.clip_shape_indices.clear();
                    for (const auto& se : shape_stack) {
                        if (se.first) pc.clip_shape_indices.push_back(se.second);
                    }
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
                                scene.cmds[pidx].cmd.transform_origin_y,
                                !scene.cmds[pidx].cmd.preserve_3d),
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
            case GRAVITY_PAINT_DRAW_IMAGE: {
                if (opts != nullptr && opts->image_resample_filter != GRAVITY_IMAGE_RESAMPLE_BILINEAR &&
                    cmd.image_rgba != nullptr && cmd.image_width > 0U && cmd.image_height > 0U &&
                    (cmd.image_width > 1U || cmd.image_height > 1U) &&
                    std::isfinite(cmd.rect.width) && std::isfinite(cmd.rect.height) &&
                    cmd.rect.width >= 1.0F && cmd.rect.height >= 1.0F) {
                    const float sx_ratio = cmd.rect.width / static_cast<float>(cmd.image_width);
                    const float sy_ratio = cmd.rect.height / static_cast<float>(cmd.image_height);
                    auto is_exact_int_up = [](float ratio) noexcept -> bool {
                        return ratio >= 1.0F - kDetEps && std::fabs(ratio - std::round(ratio)) <= kDetEps;
                    };
                    const bool exact_int_upscale =
                        is_exact_int_up(sx_ratio) && is_exact_int_up(sy_ratio) &&
                        (sx_ratio >= 2.0F - kDetEps || sy_ratio >= 2.0F - kDetEps);
                    const double dw_d = std::round(static_cast<double>(cmd.rect.width));
                    const double dh_d = std::round(static_cast<double>(cmd.rect.height));
                    const bool near_int_size =
                        (std::fabs(static_cast<double>(cmd.rect.width) - dw_d) <=
                             static_cast<double>(kResampleExactIntScaleEps) &&
                         std::fabs(static_cast<double>(cmd.rect.height) - dh_d) <=
                             static_cast<double>(kResampleExactIntScaleEps));
                    if (!exact_int_upscale && near_int_size && dw_d >= 1.0 && dh_d >= 1.0 &&
                        dw_d <= static_cast<double>(UINT32_MAX) && dh_d <= static_cast<double>(UINT32_MAX)) {
                        const uint32_t dw = static_cast<uint32_t>(dw_d);
                        const uint32_t dh = static_cast<uint32_t>(dh_d);
                        /* Require full Lanczos-a kernel diameter (2*a px) on both axes in AUTO mode so
                           ultra-thin vector strips (e.g. 2x32) do not suffer clamped-boundary ringing. */
                        const bool auto_size_eligible =
                            (opts->image_resample_filter != GRAVITY_IMAGE_RESAMPLE_AUTO) ||
                            (dw >= kResampleMinHqAutoDim && dh >= kResampleMinHqAutoDim);
                        if (auto_size_eligible && (dw != cmd.image_width || dh != cmd.image_height)) {
                            uint32_t found_idx = UINT32_MAX;
                            for (size_t ri = 0U; ri < scene.resampled_images.size(); ++ri) {
                                const ResampledImageEntry& e = scene.resampled_images[ri];
                                if (e.src_ptr == cmd.image_rgba && e.src_w == cmd.image_width &&
                                    e.src_h == cmd.image_height && e.dst_w == dw && e.dst_h == dh &&
                                    e.filter == opts->image_resample_filter) {
                                    found_idx = static_cast<uint32_t>(ri);
                                    break;
                                }
                            }
                            if (found_idx != UINT32_MAX) {
                                pc.resampled_img_idx = found_idx;
                            } else {
                                ResampledImageEntry entry{};
                                entry.src_ptr = cmd.image_rgba;
                                entry.src_w = cmd.image_width;
                                entry.src_h = cmd.image_height;
                                entry.dst_w = dw;
                                entry.dst_h = dh;
                                entry.filter = opts->image_resample_filter;
                                if (resample_rgba_hq(cmd.image_rgba, cmd.image_width, cmd.image_height,
                                                     dw, dh, opts->image_resample_filter, entry.rgba)) {
                                    pc.resampled_img_idx = static_cast<uint32_t>(scene.resampled_images.size());
                                    scene.resampled_images.push_back(std::move(entry));
                                }
                            }
                        }
                    }
                }
                pc.bounds = command_drawable_bounds(cmd, pc.active_clip, nullptr);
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
            if (pc.resampled_img_idx < scene.resampled_images.size()) {
                const ResampledImageEntry& re = scene.resampled_images[pc.resampled_img_idx];
                GravityPaintCommand img_cmd = pc.cmd;
                img_cmd.image_rgba = re.rgba.data();
                img_cmd.image_width = re.dst_w;
                img_cmd.image_height = re.dst_h;
                draw_image_bilinear(surf, img_cmd, scissor, mask_ptr);
            } else {
                draw_image_bilinear(surf, pc.cmd, scissor, mask_ptr);
            }
            break;
        case GRAVITY_PAINT_STROKE_BORDER:
            stroke_border_aa(surf, pc.cmd, scissor, use_simd, mask_ptr);
            break;
        case GRAVITY_PAINT_BORDER_IMAGE:
            draw_border_image_9slice(surf, pc.cmd, scissor, use_simd, mask_ptr);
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

/* CSS Transforms 2 §5/§6/§11: Double-precision 4x4 homogeneous transform algebra. */
constexpr size_t kMat4Dim = 4U;
constexpr size_t kMat4Elems = static_cast<size_t>(GRAVITY_CSS_TRANSFORM_3D_MATRIX_ELEMS);
constexpr double kCssPerspectiveMinPxD = 1.0; /* CSS Transforms 2 §9: perspective < 1px clamps to 1px. */
constexpr double kDetEpsD = 1e-9;
constexpr double kPerspWMinD = 1e-4;
constexpr double kP3DZSortEps = 1e-3;
constexpr size_t kMat3Elems = 9U; /* 3x3 planar projective homography */
using Mat4D = std::array<double, kMat4Elems>;
using Mat3D = std::array<double, kMat3Elems>;

Mat4D mat4_identity() noexcept {
    return Mat4D{1.0, 0.0, 0.0, 0.0,
                 0.0, 1.0, 0.0, 0.0,
                 0.0, 0.0, 1.0, 0.0,
                 0.0, 0.0, 0.0, 1.0};
}

Mat4D mat4_mul(const Mat4D& a, const Mat4D& b) noexcept {
    Mat4D r{};
    for (size_t row = 0U; row < kMat4Dim; ++row) {
        for (size_t col = 0U; col < kMat4Dim; ++col) {
            double s = 0.0;
            for (size_t k = 0U; k < kMat4Dim; ++k) {
                s += a[row * kMat4Dim + k] * b[k * kMat4Dim + col];
            }
            r[row * kMat4Dim + col] = s;
        }
    }
    return r;
}

Mat4D mat4_translate(double tx, double ty, double tz) noexcept {
    Mat4D m = mat4_identity();
    m[3] = tx;
    m[7] = ty;
    m[11] = tz;
    return m;
}

Mat4D mat4_perspective_abs(double d_px, double pox, double poy) noexcept {
    const double d_eff = std::max(d_px, kCssPerspectiveMinPxD);
    Mat4D p = mat4_identity();
    p[14] = -1.0 / d_eff;
    return mat4_mul(mat4_translate(pox, poy, 0.0), mat4_mul(p, mat4_translate(-pox, -poy, 0.0)));
}

Mat4D mat4_from_elem_transform(const GravityCssTransform2D& xf,
                               const GravityCssTransform3D& xf3d,
                               const GravityRect& origin_rect,
                               bool has_origin,
                               float origin_off_x,
                               float origin_off_y,
                               bool include_parent_perspective) noexcept {
    const double ox = has_origin ? (static_cast<double>(origin_rect.x) + static_cast<double>(origin_off_x))
                                 : (static_cast<double>(origin_rect.x) + static_cast<double>(origin_rect.width) * 0.5);
    const double oy = has_origin ? (static_cast<double>(origin_rect.y) + static_cast<double>(origin_off_y))
                                 : (static_cast<double>(origin_rect.y) + static_cast<double>(origin_rect.height) * 0.5);
    const double oz = static_cast<double>(xf3d.transform_origin_z_px);
    Mat4D local = mat4_identity();
    if (xf3d.has_3d) {
        for (size_t k = 0U; k < kMat4Elems; ++k) {
            local[k] = static_cast<double>(xf3d.m[k]);
        }
    } else if (xf.has_transform) {
        local[0] = static_cast<double>(xf.a);
        local[1] = static_cast<double>(xf.c);
        local[3] = static_cast<double>(xf.tx);
        local[4] = static_cast<double>(xf.b);
        local[5] = static_cast<double>(xf.d);
        local[7] = static_cast<double>(xf.ty);
    }
    Mat4D m = mat4_mul(mat4_translate(ox, oy, oz), mat4_mul(local, mat4_translate(-ox, -oy, -oz)));
    if (include_parent_perspective && xf3d.child_perspective_px > 0.0F) {
        const double ppx = xf3d.has_perspective_origin ? static_cast<double>(xf3d.perspective_origin_x_px) : ox;
        const double ppy = xf3d.has_perspective_origin ? static_cast<double>(xf3d.perspective_origin_y_px) : oy;
        m = mat4_mul(mat4_perspective_abs(static_cast<double>(xf3d.child_perspective_px), ppx, ppy), m);
    }
    return m;
}

/* Exact 4x4 determinant via 2x2 Laplace expansion (CSS Transforms 2 §2 / §11). */
double mat4_det(const Mat4D& m) noexcept {
    const double s0 = m[0] * m[5] - m[1] * m[4];
    const double s1 = m[0] * m[6] - m[2] * m[4];
    const double s2 = m[0] * m[7] - m[3] * m[4];
    const double s3 = m[1] * m[6] - m[2] * m[5];
    const double s4 = m[1] * m[7] - m[3] * m[5];
    const double s5 = m[2] * m[7] - m[3] * m[6];
    const double c5 = m[10] * m[15] - m[11] * m[14];
    const double c4 = m[9] * m[15] - m[11] * m[13];
    const double c3 = m[9] * m[14] - m[10] * m[13];
    const double c2 = m[8] * m[15] - m[11] * m[12];
    const double c1 = m[8] * m[14] - m[10] * m[12];
    const double c0 = m[8] * m[13] - m[9] * m[12];
    return s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
}

/* Extract planar z=0 homography H: (src_x, src_y, 1) -> (dst_x, dst_y, dst_w) and invert it. */
bool invert_homography_from_mat4(const Mat4D& m,
                                 Mat3D& out_h_inv,
                                 double& out_det_h,
                                 double& out_det_m) noexcept {
    out_det_m = mat4_det(m);
    if (std::fabs(out_det_m) <= kDetEpsD) {
        out_det_h = 0.0;
        return false;
    }
    const Mat3D h{m[0], m[1], m[3], m[4], m[5], m[7], m[12], m[13], m[15]};
    const double c00 = h[4] * h[8] - h[5] * h[7];
    const double c01 = -(h[3] * h[8] - h[5] * h[6]);
    const double c02 = h[3] * h[7] - h[4] * h[6];
    const double det = h[0] * c00 + h[1] * c01 + h[2] * c02;
    out_det_h = det;
    if (std::fabs(det) <= kDetEpsD) return false;
    const double inv_det = 1.0 / det;
    out_h_inv = Mat3D{
        c00 * inv_det,
        -(h[1] * h[8] - h[2] * h[7]) * inv_det,
        (h[1] * h[5] - h[2] * h[4]) * inv_det,
        c01 * inv_det,
        (h[0] * h[8] - h[2] * h[6]) * inv_det,
        -(h[0] * h[5] - h[2] * h[3]) * inv_det,
        c02 * inv_det,
        -(h[0] * h[7] - h[1] * h[6]) * inv_det,
        (h[0] * h[4] - h[1] * h[3]) * inv_det};
    return true;
}

/* Clip transformed 4-corner quad against w >= kPerspWMinD (Sutherland-Hodgman) and compute screen AABB. */
GravityRect compute_transformed_dst_bounds_mat4(const GravityRect& src_bounds,
                                                const Mat4D& m) noexcept {
    if (src_bounds.width <= 0.0F || src_bounds.height <= 0.0F) return GravityRect{};
    const double x0 = static_cast<double>(src_bounds.x) - static_cast<double>(kTransformMarginPx);
    const double y0 = static_cast<double>(src_bounds.y) - static_cast<double>(kTransformMarginPx);
    const double x1 = static_cast<double>(src_bounds.x + src_bounds.width) + static_cast<double>(kTransformMarginPx);
    const double y1 = static_cast<double>(src_bounds.y + src_bounds.height) + static_cast<double>(kTransformMarginPx);
    struct HVert { double x; double y; double w; };
    auto xform = [&](double x, double y) noexcept -> HVert {
        return HVert{
            m[0] * x + m[1] * y + m[3],
            m[4] * x + m[5] * y + m[7],
            m[12] * x + m[13] * y + m[15]};
    };
    const std::array<HVert, 4U> quad{xform(x0, y0), xform(x1, y0), xform(x1, y1), xform(x0, y1)};
    double min_x = 0.0, min_y = 0.0, max_x = 0.0, max_y = 0.0;
    bool first = true;
    auto push_pt = [&](double px, double py) noexcept {
        if (first) {
            min_x = max_x = px;
            min_y = max_y = py;
            first = false;
        } else {
            min_x = std::min(min_x, px);
            min_y = std::min(min_y, py);
            max_x = std::max(max_x, px);
            max_y = std::max(max_y, py);
        }
    };
    for (size_t i = 0U; i < 4U; ++i) {
        const HVert& a = quad[i];
        const HVert& b = quad[(i + 1U) & 3U];
        const bool a_in = (a.w >= kPerspWMinD);
        const bool b_in = (b.w >= kPerspWMinD);
        if (a_in) {
            push_pt(a.x / a.w, a.y / a.w);
        }
        if (a_in != b_in) {
            const double denom = b.w - a.w;
            if (std::fabs(denom) > kDetEpsD) {
                const double t = (kPerspWMinD - a.w) / denom;
                push_pt((a.x + t * (b.x - a.x)) / kPerspWMinD,
                        (a.y + t * (b.y - a.y)) / kPerspWMinD);
            }
        }
    }
    if (first) return GravityRect{};
    const float fx0 = static_cast<float>(std::floor(min_x));
    const float fy0 = static_cast<float>(std::floor(min_y));
    const float fx1 = static_cast<float>(std::ceil(max_x));
    const float fy1 = static_cast<float>(std::ceil(max_y));
    return GravityRect{fx0, fy0, std::max(0.0F, fx1 - fx0), std::max(0.0F, fy1 - fy0)};
}

GravityRect compute_transformed_dst_bounds(const GravityRect& src_bounds,
                                           const GravityCssTransform2D& xf,
                                           const GravityCssTransform3D& xf3d,
                                           const GravityRect& origin_rect,
                                           bool has_origin,
                                           float origin_off_x,
                                           float origin_off_y,
                                           bool include_parent_perspective) noexcept {
    const Mat4D m = mat4_from_elem_transform(
        xf, xf3d, origin_rect, has_origin, origin_off_x, origin_off_y, include_parent_perspective);
    return compute_transformed_dst_bounds_mat4(src_bounds, m);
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
                               float origin_off_y = 0.0F,
                               bool backface_hidden = false,
                               bool use_simd = true,
                               const ClipMaskView* clip_mask = nullptr) {
    const Mat4D m = mat4_from_elem_transform(
        xf, xf3d, origin_rect, has_origin, origin_off_x, origin_off_y, true);
    Mat3D h_inv_d{};
    double det_h = 0.0;
    double det_m = 0.0;
    if (!invert_homography_from_mat4(m, h_inv_d, det_h, det_m)) return;
    /* CSS Transforms 2 §11: exact Cramer backface test (M^-1)[2,2] = det(H) / det(M) <= 0. */
    if (backface_hidden && (det_h * det_m <= 0.0)) return;

    std::array<float, 9U> h_inv{};
    for (size_t k = 0U; k < 9U; ++k) h_inv[k] = static_cast<float>(h_inv_d[k]);

    const GravityRect full{
        static_cast<float>(parent.origin_x), static_cast<float>(parent.origin_y),
        static_cast<float>(parent.width), static_cast<float>(parent.height)};
    const GravityRect dst_rect =
        intersect_rect(intersect_rect(full, clip),
                       compute_transformed_dst_bounds_mat4(src_bounds, m));
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    if (!compute_clipped_bounds(parent, dst_rect, clip, bx0, by0, bx1, by1)) return;

    const int32_t tx0 = (bx0 - parent.origin_x) / kTileSize;
    const int32_t ty0 = (by0 - parent.origin_y) / kTileSize;
    const int32_t tx1 = ((bx1 - 1 - parent.origin_x) / kTileSize) + 1;
    const int32_t ty1 = ((by1 - 1 - parent.origin_y) / kTileSize) + 1;
    const int32_t tiles_x = tx1 - tx0;
    const size_t total_tiles =
        static_cast<size_t>(tiles_x) * static_cast<size_t>(ty1 - ty0);
    /* Derive axis-alignment directly from planar homography H^-1 (captures perspective*translateZ scales too!). */
    const bool axis_aligned =
        (std::fabs(h_inv_d[6]) <= kDetEpsD && std::fabs(h_inv_d[7]) <= kDetEpsD &&
         std::fabs(h_inv_d[1]) <= kDetEpsD && std::fabs(h_inv_d[3]) <= kDetEpsD &&
         std::fabs(h_inv_d[8]) > kDetEpsD && std::fabs(h_inv_d[0]) > kDetEpsD &&
         std::fabs(h_inv_d[4]) > kDetEpsD);
    const float eff_sx = axis_aligned ? static_cast<float>(h_inv_d[8] / h_inv_d[0]) : 0.0F;
    const float eff_sy = axis_aligned ? static_cast<float>(h_inv_d[8] / h_inv_d[4]) : 0.0F;
    const float eff_tx = axis_aligned ? static_cast<float>(-h_inv_d[2] / h_inv_d[0]) : xf.tx;
    const float eff_ty = axis_aligned ? static_cast<float>(-h_inv_d[5] / h_inv_d[4]) : xf.ty;
    const bool pure_translate =
        (axis_aligned && std::fabs(eff_sx - 1.0F) <= kDetEps && std::fabs(eff_sy - 1.0F) <= kDetEps);
    auto is_exact_int_scale = [](float s) noexcept -> bool {
        const float a = std::fabs(s);
        return a >= 2.0F - kDetEps && std::fabs(a - std::round(a)) <= kDetEps;
    };
    const bool exact_int_upscale =
        (axis_aligned && !pure_translate && is_exact_int_scale(eff_sx) && is_exact_int_scale(eff_sy));
    const bool has_clip_mask = (clip_mask != nullptr && !clip_mask->empty());
    const bool allow_projective_simd_span =
        (!pure_translate && !axis_aligned && !has_clip_mask);
    const bool run_avx2_span = (use_simd && cpu_has_avx2_cached());

    struct WarpCtx {
        const PixelSurface& parent;
        const PixelSurface& src_surf;
        std::array<float, 9U> h_inv;
        float tx;
        float ty;
        float clamp_x0;
        float clamp_y0;
        float clamp_x1;
        float clamp_y1;
        bool use_rect_clamp;
        bool pure_translate;
        bool axis_aligned;
        bool exact_int_upscale;
        bool allow_projective_simd_span;
        bool run_avx2_span;
        const ClipMaskView* clip_mask;
        int bx0;
        int by0;
        int bx1;
        int by1;
        int32_t tx0;
        int32_t ty0;
        int32_t tiles_x;
    } wctx{parent, src_surf, h_inv, eff_tx, eff_ty,
           origin_rect.x - static_cast<float>(src_surf.origin_x),
           origin_rect.y - static_cast<float>(src_surf.origin_y),
           origin_rect.x + origin_rect.width - static_cast<float>(src_surf.origin_x),
           origin_rect.y + origin_rect.height - static_cast<float>(src_surf.origin_y),
           (axis_aligned && !pure_translate && origin_rect.width >= 1.0F && origin_rect.height >= 1.0F &&
            src_bounds.x >= origin_rect.x - kHalf && src_bounds.y >= origin_rect.y - kHalf &&
            src_bounds.x + src_bounds.width <= origin_rect.x + origin_rect.width + kHalf &&
            src_bounds.y + src_bounds.height <= origin_rect.y + origin_rect.height + kHalf),
           pure_translate, axis_aligned, exact_int_upscale,
           allow_projective_simd_span, run_avx2_span, has_clip_mask ? clip_mask : nullptr,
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
            if (c->allow_projective_simd_span) {
                const size_t span_len = static_cast<size_t>(px1 - px0);
                const float src_off_x = static_cast<float>(c->src_surf.origin_x);
                const float src_off_y = static_cast<float>(c->src_surf.origin_y);
                const float qx0 = static_cast<float>(px0) + kHalf;
                for (int py = py0; py < py1; ++py) {
                    const float qy = static_cast<float>(py) + kHalf;
                    const float u0 = c->h_inv[0] * qx0 + c->h_inv[1] * qy + c->h_inv[2];
                    const float v0 = c->h_inv[3] * qx0 + c->h_inv[4] * qy + c->h_inv[5];
                    const float w0 = c->h_inv[6] * qx0 + c->h_inv[7] * qy + c->h_inv[8];
                    uint8_t* dst_row = surface_pixel_ptr(c->parent, px0, py);
                    if (c->run_avx2_span) {
                        gravity::paint_internal::projective_sample_blend_span_simd(
                            dst_row, c->src_surf.rgba, c->src_surf.width, c->src_surf.height,
                            c->src_surf.stride_px, span_len,
                            u0, c->h_inv[0], v0, c->h_inv[3], w0, c->h_inv[6],
                            src_off_x, src_off_y);
                    } else {
                        gravity::paint_internal::projective_sample_blend_span_scalar(
                            dst_row, c->src_surf.rgba, c->src_surf.width, c->src_surf.height,
                            c->src_surf.stride_px, span_len,
                            u0, c->h_inv[0], v0, c->h_inv[3], w0, c->h_inv[6],
                            src_off_x, src_off_y);
                    }
                }
                continue;
            }
            for (int py = py0; py < py1; ++py) {
                const float qy = static_cast<float>(py) + kHalf;
                for (int px = px0; px < px1; ++px) {
                    const float qx = static_cast<float>(px) + kHalf;
                    float clip_cov = 1.0F;
                    if (c->clip_mask != nullptr) {
                        clip_cov = eval_clip_mask(qx, qy, c->clip_mask);
                        if (clip_cov <= 0.0F) continue;
                    }
                    float sx = 0.0F;
                    float sy = 0.0F;
                    if (c->pure_translate) {
                        sx = static_cast<float>(px) - c->tx;
                        sy = static_cast<float>(py) - c->ty;
                    } else {
                        const float sw = c->h_inv[6] * qx + c->h_inv[7] * qy + c->h_inv[8];
                        if (sw <= kPerspWMin) continue;
                        sx = (c->h_inv[0] * qx + c->h_inv[1] * qy + c->h_inv[2]) / sw - kHalf;
                        sy = (c->h_inv[3] * qx + c->h_inv[4] * qy + c->h_inv[5]) / sw - kHalf;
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
                            GravityCssColor{sp[0], sp[1], sp[2], sp[3]}, clip_cov);
                        continue;
                    }
                    static constexpr float kAreaBoxMinInvScale = 1.05F;
                    static constexpr float kAreaBoxMaxFootprint = 16.0F;
                    if (c->axis_aligned && !c->pure_translate &&
                        (std::fabs(c->h_inv[0] / c->h_inv[8]) > kAreaBoxMinInvScale ||
                         std::fabs(c->h_inv[4] / c->h_inv[8]) > kAreaBoxMinInvScale)) {
                        /* Exact premultiplied area box filter for axis-aligned minification (Nyquist anti-aliasing). */
                        const float inv_sx = std::min(kAreaBoxMaxFootprint, std::fabs(c->h_inv[0] / c->h_inv[8]));
                        const float inv_sy = std::min(kAreaBoxMaxFootprint, std::fabs(c->h_inv[4] / c->h_inv[8]));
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
                                    surface_pixel_ptr(c->parent, px, py), src, clip_cov);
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
                        surface_pixel_ptr(c->parent, px, py), src, clip_cov);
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
                     const GravityJobSystemPort& job_sys);

/* CSS Transforms 2 §6: True 3D Rendering Context (transform-style: preserve-3d) with
   unflattened 4x4 matrix accumulation, backface culling, and exact per-pixel projective Z-sorting. */
void rasterize_preserve_3d_context(const PixelSurface& dst,
                                   const PreparedScene& scene,
                                   size_t push_idx,
                                   size_t pop_idx,
                                   bool use_simd,
                                   const GravityJobSystemPort& job_sys) {
    const GravityPaintCommand& p3_cmd = scene.cmds[push_idx].cmd;
    const GravityRect& pop_clip = scene.cmds[pop_idx].active_clip;
    const ClipMaskView pop_mask{
        scene.clip_shapes.data(),
        scene.cmds[pop_idx].clip_shape_indices.empty()
            ? nullptr
            : scene.cmds[pop_idx].clip_shape_indices.data(),
        scene.cmds[pop_idx].clip_shape_indices.size()};
    const ClipMaskView* mask_ptr = pop_mask.empty() ? nullptr : &pop_mask;

    Mat4D root_mat = mat4_identity();
    if (p3_cmd.transform_3d.child_perspective_px > 0.0F) {
        const double ppx = p3_cmd.transform_3d.has_perspective_origin
                               ? static_cast<double>(p3_cmd.transform_3d.perspective_origin_x_px)
                               : (static_cast<double>(p3_cmd.rect.x) + static_cast<double>(p3_cmd.rect.width) * 0.5);
        const double ppy = p3_cmd.transform_3d.has_perspective_origin
                               ? static_cast<double>(p3_cmd.transform_3d.perspective_origin_y_px)
                               : (static_cast<double>(p3_cmd.rect.y) + static_cast<double>(p3_cmd.rect.height) * 0.5);
        root_mat = mat4_perspective_abs(static_cast<double>(p3_cmd.transform_3d.child_perspective_px), ppx, ppy);
    }

    struct RawPlane {
        size_t start_idx = 0U;
        size_t end_idx = 0U;
        size_t paint_order = 0U;
        Mat4D world_mat{};
        GravityRect local_bounds{};
        bool backface_hidden = false;
    };
    struct P3DFrame {
        Mat4D world_self{};
        Mat4D world_children{};
        bool backface_hidden = false;
        size_t end_idx = 0U;
        size_t cursor = 0U;
    };

    std::vector<RawPlane> raw_planes;
    std::vector<P3DFrame> frames;
    frames.push_back(P3DFrame{root_mat, root_mat, false, pop_idx, push_idx + 1U});

    while (!frames.empty()) {
        P3DFrame& fr = frames.back();
        if (fr.cursor >= fr.end_idx) {
            frames.pop_back();
            continue;
        }
        const size_t idx = fr.cursor;
        const PreparedCommand& pc = scene.cmds[idx];
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_TRANSFORM && pc.match_idx > static_cast<int32_t>(idx)) {
            const size_t c_pop = static_cast<size_t>(pc.match_idx);
            fr.cursor = c_pop + 1U;
            const Mat4D m_local = mat4_from_elem_transform(
                pc.cmd.transform, pc.cmd.transform_3d, pc.cmd.rect,
                pc.cmd.has_transform_origin, pc.cmd.transform_origin_x, pc.cmd.transform_origin_y,
                false);
            const Mat4D w_node = mat4_mul(fr.world_children, m_local);
            if (pc.cmd.preserve_3d &&
                frames.size() < static_cast<size_t>(GRAVITY_CSS_TRANSFORM_3D_MAX_PRESERVE_DEPTH)) {
                Mat4D w_child = w_node;
                if (pc.cmd.transform_3d.child_perspective_px > 0.0F) {
                    const double ppx = pc.cmd.transform_3d.has_perspective_origin
                                           ? static_cast<double>(pc.cmd.transform_3d.perspective_origin_x_px)
                                           : (static_cast<double>(pc.cmd.rect.x) + static_cast<double>(pc.cmd.rect.width) * 0.5);
                    const double ppy = pc.cmd.transform_3d.has_perspective_origin
                                           ? static_cast<double>(pc.cmd.transform_3d.perspective_origin_y_px)
                                           : (static_cast<double>(pc.cmd.rect.y) + static_cast<double>(pc.cmd.rect.height) * 0.5);
                    w_child = mat4_mul(
                        w_node,
                        mat4_perspective_abs(static_cast<double>(pc.cmd.transform_3d.child_perspective_px), ppx, ppy));
                }
                frames.push_back(P3DFrame{w_node, w_child, pc.cmd.backface_hidden, c_pop, idx + 1U});
            } else {
                GravityRect lb = pc.bounds;
                if (idx + 1U < c_pop && scene.cmds[idx + 1U].cmd.kind == GRAVITY_PAINT_PUSH_LAYER_FX) {
                    const GravityPaintCommand& fx_c = scene.cmds[idx + 1U].cmd;
                    const float ds_pad = fx_c.filter.has_drop_shadow
                                             ? (std::max(std::fabs(fx_c.filter.drop_shadow.offset_x_px),
                                                         std::fabs(fx_c.filter.drop_shadow.offset_y_px)) +
                                                fx_c.filter.drop_shadow.blur_px * kBlurSigmaRadiusMult)
                                             : 0.0F;
                    const float fpad = fx_c.filter.blur_px * kBlurSigmaRadiusMult + ds_pad;
                    if (fpad > 0.0F && lb.width > 0.0F && lb.height > 0.0F) {
                        lb = GravityRect{lb.x - fpad, lb.y - fpad,
                                         lb.width + 2.0F * fpad, lb.height + 2.0F * fpad};
                    }
                }
                if (lb.width > 0.0F && lb.height > 0.0F) {
                    raw_planes.push_back(RawPlane{
                        idx + 1U, c_pop, raw_planes.size(), w_node, lb, pc.cmd.backface_hidden});
                }
            }
            continue;
        }
        /* Direct non-transform commands belonging to this preserve-3d container's own plane. */
        const size_t span_start = idx;
        size_t span_end = idx;
        GravityRect span_bounds{};
        while (span_end < fr.end_idx) {
            const PreparedCommand& sc = scene.cmds[span_end];
            if (sc.cmd.kind == GRAVITY_PAINT_PUSH_TRANSFORM) break;
            if ((sc.cmd.kind == GRAVITY_PAINT_PUSH_OPACITY ||
                 sc.cmd.kind == GRAVITY_PAINT_PUSH_LAYER_FX ||
                 sc.cmd.kind == GRAVITY_PAINT_PUSH_PRESERVE_3D) &&
                sc.match_idx > static_cast<int32_t>(span_end)) {
                span_bounds = union_rect(span_bounds, sc.bounds);
                span_end = static_cast<size_t>(sc.match_idx) + 1U;
                continue;
            }
            span_bounds = union_rect(span_bounds, sc.bounds);
            ++span_end;
        }
        fr.cursor = span_end;
        if (span_bounds.width > 0.0F && span_bounds.height > 0.0F) {
            raw_planes.push_back(RawPlane{
                span_start, span_end, raw_planes.size(), fr.world_self, span_bounds, fr.backface_hidden});
        }
    }

    if (raw_planes.empty()) return;

    struct RasterPlane {
        std::vector<uint8_t> rgba;
        PixelSurface surf{};
        std::array<float, 9U> h_inv{};
        double z_a = 0.0;
        double z_b = 0.0;
        double z_c = 0.0;
        size_t paint_order = 0U;
        bool axis_aligned_scale = false;
        float clamp_x0 = 0.0F;
        float clamp_y0 = 0.0F;
        float clamp_x1 = 0.0F;
        float clamp_y1 = 0.0F;
        int bx0 = 0;
        int by0 = 0;
        int bx1 = 0;
        int by1 = 0;
    };

    const GravityRect full_dst{
        static_cast<float>(dst.origin_x), static_cast<float>(dst.origin_y),
        static_cast<float>(dst.width), static_cast<float>(dst.height)};
    const GravityRect eff_clip = intersect_rect(full_dst, pop_clip);
    if (eff_clip.width <= 0.0F || eff_clip.height <= 0.0F) return;

    constexpr uint32_t kMaxP3DPlaneDim = 4096U;
    constexpr size_t kMaxP3DPlanePixels = 4U * 1024U * 1024U;
    constexpr int32_t kPlaneBorderPadPx = 1;

    std::vector<RasterPlane> active_planes;
    active_planes.reserve(raw_planes.size());
    GravityRect union_dst{};

    for (const RawPlane& rp : raw_planes) {
        Mat3D h_inv_d{};
        double det_h = 0.0;
        double det_m = 0.0;
        if (!invert_homography_from_mat4(rp.world_mat, h_inv_d, det_h, det_m)) continue;
        if (rp.backface_hidden && (det_h * det_m <= 0.0)) continue;

        const GravityRect proj_rect = compute_transformed_dst_bounds_mat4(rp.local_bounds, rp.world_mat);
        int pbx0 = 0, pby0 = 0, pbx1 = 0, pby1 = 0;
        if (!compute_clipped_bounds(dst, proj_rect, eff_clip, pbx0, pby0, pbx1, pby1)) continue;

        const int32_t ox0 = static_cast<int32_t>(std::floor(rp.local_bounds.x)) - kPlaneBorderPadPx;
        const int32_t oy0 = static_cast<int32_t>(std::floor(rp.local_bounds.y)) - kPlaneBorderPadPx;
        const int32_t ox1 = static_cast<int32_t>(std::ceil(rp.local_bounds.x + rp.local_bounds.width)) + kPlaneBorderPadPx;
        const int32_t oy1 = static_cast<int32_t>(std::ceil(rp.local_bounds.y + rp.local_bounds.height)) + kPlaneBorderPadPx;
        const int64_t ow = static_cast<int64_t>(ox1) - ox0;
        const int64_t oh = static_cast<int64_t>(oy1) - oy0;
        if (ow <= 0 || oh <= 0 ||
            ow > static_cast<int64_t>(kMaxP3DPlaneDim) ||
            oh > static_cast<int64_t>(kMaxP3DPlaneDim) ||
            static_cast<size_t>(ow) * static_cast<size_t>(oh) > kMaxP3DPlanePixels) {
            continue;
        }

        RasterPlane pl{};
        pl.rgba.assign(static_cast<size_t>(ow) * static_cast<size_t>(oh) * kRgbaBytesPerPixel, 0U);
        pl.surf = PixelSurface{pl.rgba.data(), ox0, oy0, static_cast<uint32_t>(ow),
                               static_cast<uint32_t>(oh), static_cast<uint32_t>(ow)};
        rasterize_range(pl.surf, scene, rp.start_idx, rp.end_idx, use_simd, job_sys);

        for (size_t k = 0U; k < 9U; ++k) pl.h_inv[k] = static_cast<float>(h_inv_d[k]);
        const bool aa_plane =
            (std::fabs(h_inv_d[6]) <= kDetEpsD && std::fabs(h_inv_d[7]) <= kDetEpsD &&
             std::fabs(h_inv_d[1]) <= kDetEpsD && std::fabs(h_inv_d[3]) <= kDetEpsD &&
             std::fabs(h_inv_d[8]) > kDetEpsD && std::fabs(h_inv_d[0]) > kDetEpsD &&
             std::fabs(h_inv_d[4]) > kDetEpsD);
        const bool aa_not_1x = aa_plane &&
            (std::fabs(h_inv_d[8] / h_inv_d[0] - 1.0) > kDetEpsD ||
             std::fabs(h_inv_d[8] / h_inv_d[4] - 1.0) > kDetEpsD);
        pl.axis_aligned_scale = aa_not_1x;
        pl.clamp_x0 = rp.local_bounds.x - static_cast<float>(ox0);
        pl.clamp_y0 = rp.local_bounds.y - static_cast<float>(oy0);
        pl.clamp_x1 = rp.local_bounds.x + rp.local_bounds.width - static_cast<float>(ox0);
        pl.clamp_y1 = rp.local_bounds.y + rp.local_bounds.height - static_cast<float>(oy0);
        /* Linear screen-space depth z_ndc = (M[2,0]*u + M[2,1]*v + M[2,3]*w_inv) = z_a*qx + z_b*qy + z_c. */
        const double mz0 = rp.world_mat[8];
        const double mz1 = rp.world_mat[9];
        const double mz3 = rp.world_mat[11];
        pl.z_a = mz0 * h_inv_d[0] + mz1 * h_inv_d[3] + mz3 * h_inv_d[6];
        pl.z_b = mz0 * h_inv_d[1] + mz1 * h_inv_d[4] + mz3 * h_inv_d[7];
        pl.z_c = mz0 * h_inv_d[2] + mz1 * h_inv_d[5] + mz3 * h_inv_d[8];
        pl.paint_order = rp.paint_order;
        pl.bx0 = pbx0;
        pl.by0 = pby0;
        pl.bx1 = pbx1;
        pl.by1 = pby1;
        union_dst = union_rect(
            union_dst, GravityRect{static_cast<float>(pbx0), static_cast<float>(pby0),
                                   static_cast<float>(pbx1 - pbx0), static_cast<float>(pby1 - pby0)});
        active_planes.push_back(std::move(pl));
    }

    if (active_planes.empty()) return;
    for (RasterPlane& pl : active_planes) {
        pl.surf.rgba = pl.rgba.data();
    }

    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    if (!compute_clipped_bounds(dst, union_dst, eff_clip, bx0, by0, bx1, by1)) return;

    const int32_t tx0 = (bx0 - dst.origin_x) / kTileSize;
    const int32_t ty0 = (by0 - dst.origin_y) / kTileSize;
    const int32_t tx1 = ((bx1 - 1 - dst.origin_x) / kTileSize) + 1;
    const int32_t ty1 = ((by1 - 1 - dst.origin_y) / kTileSize) + 1;
    const int32_t tiles_x = tx1 - tx0;
    const size_t total_tiles =
        static_cast<size_t>(tiles_x) * static_cast<size_t>(ty1 - ty0);
    const bool run_avx2_span = (use_simd && cpu_has_avx2_cached());

    struct P3DCompositeCtx {
        const PixelSurface& dst;
        const std::vector<RasterPlane>& planes;
        const ClipMaskView* mask_ptr;
        bool run_avx2_span;
        int bx0;
        int by0;
        int bx1;
        int by1;
        int32_t tx0;
        int32_t ty0;
        int32_t tiles_x;
    } cctx{dst, active_planes, mask_ptr, run_avx2_span, bx0, by0, bx1, by1, tx0, ty0, tiles_x};

    auto run_p3d_tiles = [](size_t t_start, size_t t_end, uint32_t /*worker*/, void* raw) {
        const auto* c = static_cast<const P3DCompositeCtx*>(raw);
        constexpr double kP3DZBucketBound = 1.0e15;
        struct DepthSample {
            int64_t z_bucket;
            size_t order;
            GravityCssColor col;
        };
        std::vector<size_t> tile_planes;
        std::vector<DepthSample> samples;
        tile_planes.reserve(c->planes.size());
        samples.reserve(c->planes.size());

        for (size_t ti = t_start; ti < t_end; ++ti) {
            const int32_t tx = c->tx0 + static_cast<int32_t>(ti % static_cast<size_t>(c->tiles_x));
            const int32_t ty = c->ty0 + static_cast<int32_t>(ti / static_cast<size_t>(c->tiles_x));
            const int px0 = std::max(c->bx0, c->dst.origin_x + tx * kTileSize);
            const int py0 = std::max(c->by0, c->dst.origin_y + ty * kTileSize);
            const int px1 = std::min(c->bx1, c->dst.origin_x + (tx + 1) * kTileSize);
            const int py1 = std::min(c->by1, c->dst.origin_y + (ty + 1) * kTileSize);

            tile_planes.clear();
            for (size_t pi = 0U; pi < c->planes.size(); ++pi) {
                const RasterPlane& pl = c->planes[pi];
                if (pl.bx1 > px0 && pl.bx0 < px1 && pl.by1 > py0 && pl.by0 < py1) {
                    tile_planes.push_back(pi);
                }
            }
            if (tile_planes.empty()) continue;

            if (tile_planes.size() == 1U && c->mask_ptr == nullptr &&
                !c->planes[tile_planes[0]].axis_aligned_scale) {
                const RasterPlane& pl = c->planes[tile_planes[0]];
                const int sx0 = std::max(px0, pl.bx0);
                const int sy0 = std::max(py0, pl.by0);
                const int sx1 = std::min(px1, pl.bx1);
                const int sy1 = std::min(py1, pl.by1);
                const size_t span_len = static_cast<size_t>(sx1 - sx0);
                const float src_off_x = static_cast<float>(pl.surf.origin_x);
                const float src_off_y = static_cast<float>(pl.surf.origin_y);
                const float qx0 = static_cast<float>(sx0) + kHalf;
                for (int py = sy0; py < sy1; ++py) {
                    const float qy = static_cast<float>(py) + kHalf;
                    const float u0 = pl.h_inv[0] * qx0 + pl.h_inv[1] * qy + pl.h_inv[2];
                    const float v0 = pl.h_inv[3] * qx0 + pl.h_inv[4] * qy + pl.h_inv[5];
                    const float w0 = pl.h_inv[6] * qx0 + pl.h_inv[7] * qy + pl.h_inv[8];
                    uint8_t* dst_row = surface_pixel_ptr(c->dst, sx0, py);
                    if (c->run_avx2_span) {
                        gravity::paint_internal::projective_sample_blend_span_simd(
                            dst_row, pl.surf.rgba, pl.surf.width, pl.surf.height,
                            pl.surf.stride_px, span_len,
                            u0, pl.h_inv[0], v0, pl.h_inv[3], w0, pl.h_inv[6],
                            src_off_x, src_off_y);
                    } else {
                        gravity::paint_internal::projective_sample_blend_span_scalar(
                            dst_row, pl.surf.rgba, pl.surf.width, pl.surf.height,
                            pl.surf.stride_px, span_len,
                            u0, pl.h_inv[0], v0, pl.h_inv[3], w0, pl.h_inv[6],
                            src_off_x, src_off_y);
                    }
                }
                continue;
            }

            for (int py = py0; py < py1; ++py) {
                const float qy = static_cast<float>(py) + kHalf;
                const double qyd = static_cast<double>(py) + 0.5;
                for (int px = px0; px < px1; ++px) {
                    const float qx = static_cast<float>(px) + kHalf;
                    float clip_cov = 1.0F;
                    if (c->mask_ptr != nullptr) {
                        clip_cov = eval_clip_mask(qx, qy, c->mask_ptr);
                        if (clip_cov <= 0.0F) continue;
                    }
                    const double qxd = static_cast<double>(px) + 0.5;
                    samples.clear();
                    for (const size_t pi : tile_planes) {
                        const RasterPlane& pl = c->planes[pi];
                        if (px < pl.bx0 || px >= pl.bx1 || py < pl.by0 || py >= pl.by1) continue;
                        const float sw = pl.h_inv[6] * qx + pl.h_inv[7] * qy + pl.h_inv[8];
                        if (sw <= kPerspWMin) continue;
                        float lsx = (pl.h_inv[0] * qx + pl.h_inv[1] * qy + pl.h_inv[2]) / sw -
                                    kHalf - static_cast<float>(pl.surf.origin_x);
                        float lsy = (pl.h_inv[3] * qx + pl.h_inv[4] * qy + pl.h_inv[5]) / sw -
                                    kHalf - static_cast<float>(pl.surf.origin_y);
                        const float max_x = static_cast<float>(pl.surf.width - 1U);
                        const float max_y = static_cast<float>(pl.surf.height - 1U);
                        if (pl.axis_aligned_scale) {
                            const float lx0 = std::max(0.0F, pl.clamp_x0);
                            const float ly0 = std::max(0.0F, pl.clamp_y0);
                            const float lx1 = std::min(static_cast<float>(pl.surf.width), pl.clamp_x1);
                            const float ly1 = std::min(static_cast<float>(pl.surf.height), pl.clamp_y1);
                            if (lsx < lx0 - kHalf || lsy < ly0 - kHalf ||
                                lsx >= lx1 - kHalf || lsy >= ly1 - kHalf) {
                                continue;
                            }
                            lsx = std::clamp(lsx, lx0, std::max(lx0, std::min(max_x, lx1 - 1.0F)));
                            lsy = std::clamp(lsy, ly0, std::max(ly0, std::min(max_y, ly1 - 1.0F)));
                        } else if (lsx < 0.0F || lsy < 0.0F || lsx > max_x || lsy > max_y) {
                            continue;
                        }
                        const int ix0 = static_cast<int>(std::floor(lsx));
                        const int iy0 = static_cast<int>(std::floor(lsy));
                        const int ix1 = std::min(static_cast<int>(pl.surf.width) - 1, ix0 + 1);
                        const int iy1 = std::min(static_cast<int>(pl.surf.height) - 1, iy0 + 1);
                        const float fx = lsx - static_cast<float>(ix0);
                        const float fy = lsy - static_cast<float>(iy0);
                        const uint8_t* p00 = pl.surf.rgba +
                            (static_cast<size_t>(iy0) * pl.surf.stride_px + static_cast<size_t>(ix0)) * kRgbaBytesPerPixel;
                        const uint8_t* p10 = pl.surf.rgba +
                            (static_cast<size_t>(iy0) * pl.surf.stride_px + static_cast<size_t>(ix1)) * kRgbaBytesPerPixel;
                        const uint8_t* p01 = pl.surf.rgba +
                            (static_cast<size_t>(iy1) * pl.surf.stride_px + static_cast<size_t>(ix0)) * kRgbaBytesPerPixel;
                        const uint8_t* p11 = pl.surf.rgba +
                            (static_cast<size_t>(iy1) * pl.surf.stride_px + static_cast<size_t>(ix1)) * kRgbaBytesPerPixel;
                        if ((p00[3] | p10[3] | p01[3] | p11[3]) == 0U) continue;
                        const float w00 = (1.0F - fx) * (1.0F - fy);
                        const float w10 = fx * (1.0F - fy);
                        const float w01 = (1.0F - fx) * fy;
                        const float w11 = fx * fy;
                        const float a00 = static_cast<float>(p00[3]) * w00;
                        const float a10 = static_cast<float>(p10[3]) * w10;
                        const float a01 = static_cast<float>(p01[3]) * w01;
                        const float a11 = static_cast<float>(p11[3]) * w11;
                        const float ba = a00 + a10 + a01 + a11;
                        if (ba <= kHalf) continue;
                        const float inv_a = 1.0F / ba;
                        const long ch_max = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
                        const GravityCssColor col{
                            static_cast<uint8_t>(std::clamp(std::lround(
                                (p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11) * inv_a), 0L, ch_max)),
                            static_cast<uint8_t>(std::clamp(std::lround(
                                (p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11) * inv_a), 0L, ch_max)),
                            static_cast<uint8_t>(std::clamp(std::lround(
                                (p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11) * inv_a), 0L, ch_max)),
                            static_cast<uint8_t>(std::clamp(std::lround(ba), 0L, ch_max))};
                        const double z_ndc = pl.z_a * qxd + pl.z_b * qyd + pl.z_c;
                        if (!std::isfinite(z_ndc)) continue;
                        const double z_scaled = std::clamp(z_ndc / kP3DZSortEps, -kP3DZBucketBound, kP3DZBucketBound);
                        const int64_t z_bucket = static_cast<int64_t>(std::llround(z_scaled));
                        samples.push_back(DepthSample{z_bucket, pl.paint_order, col});
                    }
                    if (samples.empty()) continue;
                    if (samples.size() > 1U) {
                        /* Total lexicographic order on (quantized depth bucket, paint_order) satisfies C++23 SWO. */
                        std::sort(samples.begin(), samples.end(),
                                  [](const DepthSample& a, const DepthSample& b) noexcept {
                                      if (a.z_bucket != b.z_bucket) return a.z_bucket < b.z_bucket;
                                      return a.order < b.order;
                                  });
                    }
                    uint8_t* dst_px = surface_pixel_ptr(c->dst, px, py);
                    for (const DepthSample& s : samples) {
                        gravity::paint_internal::blend_pixel_scalar(dst_px, s.col, clip_cov);
                    }
                }
            }
        }
    };

    const uint32_t workers =
        (job_sys.worker_count != nullptr) ? job_sys.worker_count(job_sys.port_ctx) : 1U;
    if (job_sys.parallel_for != nullptr && workers > 1U && total_tiles >= kParallelMinTiles) {
        job_sys.parallel_for(total_tiles, 1U, run_p3d_tiles, &cctx, job_sys.port_ctx);
    } else {
        run_p3d_tiles(0U, total_tiles, 0U, &cctx);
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
                if (pc.cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                    /* CSS Backgrounds 4: clip offscreen background layer to rasterized glyph alpha mask. */
                    size_t split_idx = pop_idx;
                    for (size_t k = i + 1U; k < pop_idx; ++k) {
                        if (scene.cmds[k].cmd.kind == GRAVITY_PAINT_PUSH_CLIP &&
                            scene.cmds[k].cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                            split_idx = k;
                            break;
                        }
                    }
                    int fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
                    if (split_idx < pop_idx && pc.bounds.width > 0.0F && pc.bounds.height > 0.0F &&
                        compute_clipped_bounds(dst, pc.bounds, scene.cmds[pop_idx].active_clip, fx0, fy0, fx1, fy1)) {
                        const uint32_t fw = static_cast<uint32_t>(fx1 - fx0);
                        const uint32_t fh = static_cast<uint32_t>(fy1 - fy0);
                        const size_t nbytes = static_cast<size_t>(fw) * static_cast<size_t>(fh) * kRgbaBytesPerPixel;
                        std::vector<uint8_t> bg_buf(nbytes, 0U);
                        std::vector<uint8_t> mask_buf(nbytes, 0U);
                        const PixelSurface bg_surf{bg_buf.data(), fx0, fy0, fw, fh, fw};
                        const PixelSurface mask_surf{mask_buf.data(), fx0, fy0, fw, fh, fw};
                        rasterize_range(bg_surf, scene, i + 1U, split_idx, use_simd, job_sys);
                        rasterize_range(mask_surf, scene, split_idx + 1U, pop_idx, use_simd, job_sys);
                        constexpr uint32_t kChanMax = static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX);
                        for (size_t pi = 3U; pi < nbytes; pi += kRgbaBytesPerPixel) {
                            bg_buf[pi] = static_cast<uint8_t>(
                                (static_cast<uint32_t>(bg_buf[pi]) * static_cast<uint32_t>(mask_buf[pi]) + kChanMax / 2U) /
                                kChanMax);
                        }
                        composite_opacity_surface(dst, bg_surf, scene.cmds[pop_idx].active_clip,
                                                  1.0F, use_simd, pc.cmd.blend_mode);
                    }
                    i = pop_idx;
                    seg_start = pop_idx + 1U;
                    seg_bounds = GravityRect{};
                    continue;
                }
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
                    const ClipMaskView pop_mask{
                        scene.clip_shapes.data(),
                        scene.cmds[pop_idx].clip_shape_indices.empty()
                            ? nullptr
                            : scene.cmds[pop_idx].clip_shape_indices.data(),
                        scene.cmds[pop_idx].clip_shape_indices.size()};
                    composite_opacity_surface(dst, off_surf, scene.cmds[pop_idx].active_clip,
                                              1.0F, use_simd, pc.cmd.blend_mode, &pop_mask);
                }
                i = pop_idx;
                seg_start = pop_idx + 1U;
                seg_bounds = GravityRect{};
                continue;
            }
        }
        if (pc.cmd.kind == GRAVITY_PAINT_PUSH_PRESERVE_3D) {
            flush_seg(i);
            if (pc.match_idx > static_cast<int32_t>(i)) {
                const size_t pop_idx = static_cast<size_t>(pc.match_idx);
                rasterize_preserve_3d_context(dst, scene, i, pop_idx, use_simd, job_sys);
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
                bool cull_backface = false;
                if (pc.cmd.backface_hidden || pc.cmd.transform_3d.has_3d) {
                    const Mat4D m_chk = mat4_from_elem_transform(
                        pc.cmd.transform, pc.cmd.transform_3d, pc.cmd.rect,
                        pc.cmd.has_transform_origin, pc.cmd.transform_origin_x,
                        pc.cmd.transform_origin_y, true);
                    Mat3D h_unused{};
                    double det_h = 0.0;
                    double det_m = 0.0;
                    if (!invert_homography_from_mat4(m_chk, h_unused, det_h, det_m) ||
                        (pc.cmd.backface_hidden && det_h * det_m <= 0.0)) {
                        cull_backface = true;
                    }
                }
                if (!cull_backface && pc.bounds.width > 0.0F && pc.bounds.height > 0.0F) {
                    /* Size offscreen buffer to cover oversized or off-screen pre-transform boxes. */
                    constexpr uint32_t kMaxTransformOffscreenDim = 4096U;
                    constexpr size_t kMaxTransformOffscreenPixels = 4U * 1024U * 1024U;
                    int32_t ox0 = dst.origin_x;
                    int32_t oy0 = dst.origin_y;
                    int32_t ox1 = dst.origin_x + static_cast<int32_t>(dst.width);
                    int32_t oy1 = dst.origin_y + static_cast<int32_t>(dst.height);
                    const float det_s = std::fabs(pc.cmd.transform.a * pc.cmd.transform.d -
                                                  pc.cmd.transform.b * pc.cmd.transform.c);
                    const bool extends_offscreen =
                        (pc.cmd.rect.x < static_cast<float>(ox0) ||
                         pc.cmd.rect.y < static_cast<float>(oy0) ||
                         pc.cmd.rect.x + pc.cmd.rect.width > static_cast<float>(ox1) ||
                         pc.cmd.rect.y + pc.cmd.rect.height > static_cast<float>(oy1));
                    const bool expand_off =
                        ((!pc.cmd.transform_3d.has_3d && det_s > kDetEps && det_s < 1.0F) ||
                         pc.cmd.transform_3d.has_3d || pc.cmd.transform_3d.child_perspective_px > 0.0F ||
                         extends_offscreen);
                    const bool oversized_offscreen =
                        (expand_off && pc.cmd.rect.width > 0.0F && pc.cmd.rect.height > 0.0F &&
                         (pc.cmd.rect.width > static_cast<float>(kMaxTransformOffscreenDim) ||
                          pc.cmd.rect.height > static_cast<float>(kMaxTransformOffscreenDim) ||
                          static_cast<double>(pc.cmd.rect.width) * static_cast<double>(pc.cmd.rect.height) >
                              static_cast<double>(kMaxTransformOffscreenPixels)));
                    const bool is_axis_pos_scale_2d =
                        (!pc.cmd.transform_3d.has_3d && pc.cmd.transform_3d.child_perspective_px <= 0.0F &&
                         std::fabs(pc.cmd.transform.b) <= kDetEps && std::fabs(pc.cmd.transform.c) <= kDetEps &&
                         pc.cmd.transform.a > kDetEps && pc.cmd.transform.d > kDetEps);
                    if (oversized_offscreen && is_axis_pos_scale_2d) {
                        bool can_direct_scale = true;
                        for (size_t ci = i + 1U; ci < pop_idx; ++ci) {
                            const GravityPaintOpKind ck = scene.cmds[ci].cmd.kind;
                            if (ck != GRAVITY_PAINT_FILL_RECT && ck != GRAVITY_PAINT_STROKE_BORDER &&
                                ck != GRAVITY_PAINT_LINEAR_GRADIENT && ck != GRAVITY_PAINT_RADIAL_GRADIENT &&
                                ck != GRAVITY_PAINT_CONIC_GRADIENT && ck != GRAVITY_PAINT_DRAW_IMAGE &&
                                ck != GRAVITY_PAINT_BOX_SHADOW && ck != GRAVITY_PAINT_PUSH_CLIP &&
                                ck != GRAVITY_PAINT_POP_CLIP) {
                                can_direct_scale = false;
                                break;
                            }
                        }
                        if (can_direct_scale) {
                            const float ox = pc.cmd.has_transform_origin
                                                 ? (pc.cmd.rect.x + pc.cmd.transform_origin_x)
                                                 : (pc.cmd.rect.x + pc.cmd.rect.width * kHalf);
                            const float oy = pc.cmd.has_transform_origin
                                                 ? (pc.cmd.rect.y + pc.cmd.transform_origin_y)
                                                 : (pc.cmd.rect.y + pc.cmd.rect.height * kHalf);
                            const float sa = pc.cmd.transform.a;
                            const float sd = pc.cmd.transform.d;
                            const float smin = std::min(sa, sd);
                            const float stx = pc.cmd.transform.tx;
                            const float sty = pc.cmd.transform.ty;
                            auto map_rect = [&](const GravityRect& r) noexcept -> GravityRect {
                                return GravityRect{
                                    ox + (r.x - ox) * sa + stx,
                                    oy + (r.y - oy) * sd + sty,
                                    r.width * sa,
                                    r.height * sd};
                            };
                            const GravityRect pop_clip = scene.cmds[pop_idx].active_clip;
                            std::vector<GravityRect> dclips{pop_clip};
                            const ClipMaskView pop_mask{
                                scene.clip_shapes.data(),
                                scene.cmds[pop_idx].clip_shape_indices.empty()
                                    ? nullptr
                                    : scene.cmds[pop_idx].clip_shape_indices.data(),
                                scene.cmds[pop_idx].clip_shape_indices.size()};
                            const ClipMaskView* mp = pop_mask.empty() ? nullptr : &pop_mask;
                            for (size_t ci = i + 1U; ci < pop_idx; ++ci) {
                                GravityPaintCommand sc = scene.cmds[ci].cmd;
                                sc.rect = map_rect(sc.rect);
                                sc.radii.top_left *= smin;
                                sc.radii.top_right *= smin;
                                sc.radii.bottom_right *= smin;
                                sc.radii.bottom_left *= smin;
                                sc.border_widths.top *= sd;
                                sc.border_widths.bottom *= sd;
                                sc.border_widths.left *= sa;
                                sc.border_widths.right *= sa;
                                sc.box_shadow.offset_x_px *= sa;
                                sc.box_shadow.offset_y_px *= sd;
                                sc.box_shadow.blur_px *= smin;
                                sc.box_shadow.spread_px *= smin;
                                if (sc.kind == GRAVITY_PAINT_PUSH_CLIP) {
                                    dclips.push_back(intersect_rect(dclips.back(), sc.rect));
                                } else if (sc.kind == GRAVITY_PAINT_POP_CLIP) {
                                    if (dclips.size() > 1U) dclips.pop_back();
                                } else if (sc.kind == GRAVITY_PAINT_FILL_RECT) {
                                    fill_rect_aa(dst, sc.rect, sc.radii, sc.color, dclips.back(), use_simd, mp);
                                } else if (sc.kind == GRAVITY_PAINT_STROKE_BORDER) {
                                    stroke_border_aa(dst, sc, dclips.back(), use_simd, mp);
                                } else if (sc.kind == GRAVITY_PAINT_BOX_SHADOW) {
                                    draw_box_shadow_aa(dst, sc, dclips.back(), use_simd, mp);
                                } else if (sc.kind == GRAVITY_PAINT_LINEAR_GRADIENT ||
                                           sc.kind == GRAVITY_PAINT_RADIAL_GRADIENT ||
                                           sc.kind == GRAVITY_PAINT_CONIC_GRADIENT) {
                                    fill_gradient_aa(dst, sc, dclips.back(), use_simd, mp);
                                } else if (sc.kind == GRAVITY_PAINT_DRAW_IMAGE) {
                                    draw_image_bilinear(dst, sc, dclips.back(), mp);
                                }
                            }
                            i = pop_idx;
                            seg_start = pop_idx + 1U;
                            seg_bounds = GravityRect{};
                            continue;
                        }
                    }
                    if (expand_off && pc.cmd.rect.width > 0.0F && pc.cmd.rect.height > 0.0F) {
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
                    const ClipMaskView pop_mask{
                        scene.clip_shapes.data(),
                        scene.cmds[pop_idx].clip_shape_indices.empty()
                            ? nullptr
                            : scene.cmds[pop_idx].clip_shape_indices.data(),
                        scene.cmds[pop_idx].clip_shape_indices.size()};
                    composite_transform_tiled(
                        dst, off_surf, pc.cmd.transform, pc.cmd.transform_3d, pc.cmd.rect, pc.bounds,
                        scene.cmds[pop_idx].active_clip, job_sys,
                        pc.cmd.has_transform_origin, pc.cmd.transform_origin_x,
                        pc.cmd.transform_origin_y, pc.cmd.backface_hidden, use_simd, &pop_mask);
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
