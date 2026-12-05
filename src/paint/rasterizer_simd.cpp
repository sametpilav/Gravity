#include "rasterizer_simd_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(__AVX2__) || defined(_MSC_VER)
#include <immintrin.h>
#endif
#elif defined(__aarch64__) && !defined(_MSC_VER)
#include <arm_neon.h>
#endif

namespace gravity::paint_internal {

#if defined(__x86_64__) || defined(_M_X64) || (defined(__aarch64__) && !defined(_MSC_VER))
namespace {

constexpr float kAlphaEps = 1e-6F;
constexpr float kOpaqueThreshold = 0.999F;
constexpr uint32_t kOpaqueAlphaShift = 24U;
constexpr uint32_t kGreenShift = 8U;
constexpr uint32_t kBlueShift = 16U;
constexpr uint32_t kChannelMask = 0xFFU;

#if defined(__x86_64__) || defined(_M_X64)
__m256i pack_rgba_8lanes(const __m256& rf,
                         const __m256& gf,
                         const __m256& bf,
                         const __m256& af) noexcept {
    const __m256i v_zero = _mm256_setzero_si256();
    const __m256i v_max = _mm256_set1_epi32(static_cast<int>(GRAVITY_CSS_CHANNEL_MAX));

    const __m256i ri = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvtps_epi32(rf), v_zero), v_max);
    const __m256i gi = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvtps_epi32(gf), v_zero), v_max);
    const __m256i bi = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvtps_epi32(bf), v_zero), v_max);
    const __m256i ai = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvtps_epi32(af), v_zero), v_max);

    const __m256i rg = _mm256_or_si256(ri, _mm256_slli_epi32(gi, static_cast<int>(kGreenShift)));
    const __m256i ba = _mm256_or_si256(
        _mm256_slli_epi32(bi, static_cast<int>(kBlueShift)),
        _mm256_slli_epi32(ai, static_cast<int>(kOpaqueAlphaShift)));
    return _mm256_or_si256(rg, ba);
}
#endif /* x86_64 */

#if defined(__aarch64__) && !defined(_MSC_VER)
uint32x4_t pack_rgba_4lanes(float32x4_t rf,
                            float32x4_t gf,
                            float32x4_t bf,
                            float32x4_t af) noexcept {
    const uint32x4_t v_max = vdupq_n_u32(static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX));
    const int32x4_t v_zero = vdupq_n_s32(0);
    auto clamp_u8 = [&](float32x4_t f) -> uint32x4_t {
        const int32x4_t s = vmaxq_s32(vcvtnq_s32_f32(f), v_zero);
        return vminq_u32(vreinterpretq_u32_s32(s), v_max);
    };
    const uint32x4_t ri = clamp_u8(rf);
    const uint32x4_t gi = vshlq_n_u32(clamp_u8(gf), static_cast<int>(kGreenShift));
    const uint32x4_t bi = vshlq_n_u32(clamp_u8(bf), static_cast<int>(kBlueShift));
    const uint32x4_t ai = vshlq_n_u32(clamp_u8(af), static_cast<int>(kOpaqueAlphaShift));
    return vorrq_u32(vorrq_u32(ri, gi), vorrq_u32(bi, ai));
}
#endif /* aarch64 */

} /* namespace */
#endif /* x86_64 or aarch64 */

#if defined(__x86_64__) || defined(_M_X64)

void avx2_blend_solid_span(uint8_t* dst_rgba,
                           size_t pixel_count,
                           GravityCssColor src,
                           float coverage) noexcept {
    if (dst_rgba == nullptr || pixel_count == 0U) {
        return;
    }
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float a_s = (static_cast<float>(src.a) / max_c) * std::clamp(coverage, 0.0F, 1.0F);
    if (a_s <= kAlphaEps) {
        return;
    }

    size_t i = 0U;
    constexpr size_t kLanes = static_cast<size_t>(GRAVITY_RASTER_SIMD_LANES_AVX2);
    constexpr size_t kBytesPerPx = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);

    if (a_s >= kOpaqueThreshold) {
        const uint32_t packed = static_cast<uint32_t>(src.r) |
                                (static_cast<uint32_t>(src.g) << kGreenShift) |
                                (static_cast<uint32_t>(src.b) << kBlueShift) |
                                (static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) << kOpaqueAlphaShift);
        const __m256i v_fill = _mm256_set1_epi32(static_cast<int>(packed));
        for (; i + kLanes <= pixel_count; i += kLanes) {
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst_rgba + i * kBytesPerPx), v_fill);
        }
        for (; i < pixel_count; ++i) {
            uint8_t* d = dst_rgba + i * kBytesPerPx;
            d[0] = src.r;
            d[1] = src.g;
            d[2] = src.b;
            d[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        }
        return;
    }

    const __m256 v_as = _mm256_set1_ps(a_s);
    const __m256 v_one_minus_as = _mm256_set1_ps(1.0F - a_s);
    const __m256 v_inv_255 = _mm256_set1_ps(1.0F / max_c);
    const __m256 v_255 = _mm256_set1_ps(max_c);
    const __m256 v_one = _mm256_set1_ps(1.0F);
    const __m256 v_sr_as = _mm256_set1_ps(static_cast<float>(src.r) * a_s);
    const __m256 v_sg_as = _mm256_set1_ps(static_cast<float>(src.g) * a_s);
    const __m256 v_sb_as = _mm256_set1_ps(static_cast<float>(src.b) * a_s);
    const __m256i v_mask_ff = _mm256_set1_epi32(static_cast<int>(kChannelMask));

    for (; i + kLanes <= pixel_count; i += kLanes) {
        __m256i* ptr = reinterpret_cast<__m256i*>(dst_rgba + i * kBytesPerPx);
        const __m256i d_px = _mm256_loadu_si256(ptr);

        const __m256 dr_f = _mm256_cvtepi32_ps(_mm256_and_si256(d_px, v_mask_ff));
        const __m256 dg_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(d_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const __m256 db_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(d_px, static_cast<int>(kBlueShift)), v_mask_ff));
        const __m256 da_f = _mm256_cvtepi32_ps(
            _mm256_srli_epi32(d_px, static_cast<int>(kOpaqueAlphaShift)));

        const __m256 a_d = _mm256_mul_ps(da_f, v_inv_255);
        const __m256 inv = _mm256_mul_ps(a_d, v_one_minus_as);
        const __m256 out_a = _mm256_add_ps(v_as, inv);
        const __m256 inv_out_a = _mm256_div_ps(v_one, out_a);

        const __m256 out_r = _mm256_mul_ps(_mm256_add_ps(v_sr_as, _mm256_mul_ps(dr_f, inv)), inv_out_a);
        const __m256 out_g = _mm256_mul_ps(_mm256_add_ps(v_sg_as, _mm256_mul_ps(dg_f, inv)), inv_out_a);
        const __m256 out_b = _mm256_mul_ps(_mm256_add_ps(v_sb_as, _mm256_mul_ps(db_f, inv)), inv_out_a);
        const __m256 out_a_c = _mm256_mul_ps(out_a, v_255);

        _mm256_storeu_si256(ptr, pack_rgba_8lanes(out_r, out_g, out_b, out_a_c));
    }

    for (; i < pixel_count; ++i) {
        blend_pixel_scalar(dst_rgba + i * kBytesPerPx, src, coverage);
    }
}

void avx2_blend_rgba_span(uint8_t* dst_rgba,
                          const uint8_t* src_rgba,
                          size_t pixel_count,
                          float coverage_scale) noexcept {
    if (dst_rgba == nullptr || src_rgba == nullptr || pixel_count == 0U) {
        return;
    }
    const float cov = std::clamp(coverage_scale, 0.0F, 1.0F);
    if (cov <= kAlphaEps) {
        return;
    }

    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const __m256 v_inv_255 = _mm256_set1_ps(1.0F / max_c);
    const __m256 v_255 = _mm256_set1_ps(max_c);
    const __m256 v_cov = _mm256_set1_ps(cov);
    const __m256 v_one = _mm256_set1_ps(1.0F);
    const __m256 v_eps = _mm256_set1_ps(kAlphaEps);
    const __m256 v_opaque = _mm256_set1_ps(kOpaqueThreshold);
    const __m256i v_mask_ff = _mm256_set1_epi32(static_cast<int>(kChannelMask));
    const __m256i v_alpha_ff =
        _mm256_set1_epi32(static_cast<int>(static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) << kOpaqueAlphaShift));

    size_t i = 0U;
    constexpr size_t kLanes = static_cast<size_t>(GRAVITY_RASTER_SIMD_LANES_AVX2);
    constexpr size_t kBytesPerPx = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);

    for (; i + kLanes <= pixel_count; i += kLanes) {
        const __m256i s_px = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src_rgba + i * kBytesPerPx));
        const __m256i sa_i = _mm256_srli_epi32(s_px, static_cast<int>(kOpaqueAlphaShift));
        if (_mm256_testz_si256(sa_i, sa_i) != 0) {
            continue;
        }

        const __m256 a_s = _mm256_mul_ps(_mm256_mul_ps(_mm256_cvtepi32_ps(sa_i), v_inv_255), v_cov);
        __m256i* d_ptr = reinterpret_cast<__m256i*>(dst_rgba + i * kBytesPerPx);
        const __m256i d_px = _mm256_loadu_si256(d_ptr);

        const __m256 sr_f = _mm256_cvtepi32_ps(_mm256_and_si256(s_px, v_mask_ff));
        const __m256 sg_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(s_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const __m256 sb_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(s_px, static_cast<int>(kBlueShift)), v_mask_ff));

        const __m256 dr_f = _mm256_cvtepi32_ps(_mm256_and_si256(d_px, v_mask_ff));
        const __m256 dg_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(d_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const __m256 db_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(d_px, static_cast<int>(kBlueShift)), v_mask_ff));
        const __m256 da_f = _mm256_cvtepi32_ps(
            _mm256_srli_epi32(d_px, static_cast<int>(kOpaqueAlphaShift)));

        const __m256 a_d = _mm256_mul_ps(da_f, v_inv_255);
        const __m256 inv = _mm256_mul_ps(a_d, _mm256_sub_ps(v_one, a_s));
        const __m256 out_a = _mm256_add_ps(a_s, inv);
        const __m256 safe_den = _mm256_max_ps(out_a, v_eps);
        const __m256 inv_out_a = _mm256_div_ps(v_one, safe_den);

        const __m256 out_r = _mm256_mul_ps(
            _mm256_add_ps(_mm256_mul_ps(sr_f, a_s), _mm256_mul_ps(dr_f, inv)), inv_out_a);
        const __m256 out_g = _mm256_mul_ps(
            _mm256_add_ps(_mm256_mul_ps(sg_f, a_s), _mm256_mul_ps(dg_f, inv)), inv_out_a);
        const __m256 out_b = _mm256_mul_ps(
            _mm256_add_ps(_mm256_mul_ps(sb_f, a_s), _mm256_mul_ps(db_f, inv)), inv_out_a);
        const __m256 out_a_c = _mm256_mul_ps(out_a, v_255);

        __m256i res = pack_rgba_8lanes(out_r, out_g, out_b, out_a_c);

        const __m256i skip_mask = _mm256_castps_si256(_mm256_cmp_ps(a_s, v_eps, _CMP_LE_OQ));
        const __m256i opaque_mask = _mm256_castps_si256(_mm256_cmp_ps(a_s, v_opaque, _CMP_GE_OQ));
        const __m256i zero_mask = _mm256_castps_si256(_mm256_cmp_ps(out_a, v_eps, _CMP_LE_OQ));

        res = _mm256_andnot_si256(zero_mask, res);
        res = _mm256_blendv_epi8(res, _mm256_or_si256(s_px, v_alpha_ff), opaque_mask);
        res = _mm256_blendv_epi8(res, d_px, skip_mask);
        _mm256_storeu_si256(d_ptr, res);
    }

    for (; i < pixel_count; ++i) {
        const uint8_t* sp = src_rgba + i * kBytesPerPx;
        if (sp[3] == 0U) {
            continue;
        }
        const GravityCssColor col{sp[0], sp[1], sp[2], sp[3]};
        blend_pixel_scalar(dst_rgba + i * kBytesPerPx, col, cov);
    }
}

void avx2_blend_alpha_mask_span(uint8_t* dst_rgba,
                                const uint8_t* coverage_u8,
                                size_t pixel_count,
                                GravityCssColor src) noexcept {
    if (dst_rgba == nullptr || coverage_u8 == nullptr || pixel_count == 0U || src.a == 0U) {
        return;
    }

    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float src_alpha = static_cast<float>(src.a) / max_c;
    const __m256 v_src_alpha_div255 = _mm256_set1_ps(src_alpha / max_c);
    const __m256 v_inv_255 = _mm256_set1_ps(1.0F / max_c);
    const __m256 v_255 = _mm256_set1_ps(max_c);
    const __m256 v_one = _mm256_set1_ps(1.0F);
    const __m256 v_eps = _mm256_set1_ps(kAlphaEps);
    const __m256 v_opaque = _mm256_set1_ps(kOpaqueThreshold);
    const __m256 v_sr = _mm256_set1_ps(static_cast<float>(src.r));
    const __m256 v_sg = _mm256_set1_ps(static_cast<float>(src.g));
    const __m256 v_sb = _mm256_set1_ps(static_cast<float>(src.b));
    const __m256i v_mask_ff = _mm256_set1_epi32(static_cast<int>(kChannelMask));
    const uint32_t packed_opaque =
        static_cast<uint32_t>(src.r) |
        (static_cast<uint32_t>(src.g) << kGreenShift) |
        (static_cast<uint32_t>(src.b) << kBlueShift) |
        (static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) << kOpaqueAlphaShift);
    const __m256i v_opaque_px = _mm256_set1_epi32(static_cast<int>(packed_opaque));

    size_t i = 0U;
    constexpr size_t kLanes = static_cast<size_t>(GRAVITY_RASTER_SIMD_LANES_AVX2);
    constexpr size_t kBytesPerPx = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);

    for (; i + kLanes <= pixel_count; i += kLanes) {
        const __m128i cov8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(coverage_u8 + i));
        const __m256i cov_i = _mm256_cvtepu8_epi32(cov8);
        if (_mm256_testz_si256(cov_i, cov_i) != 0) {
            continue;
        }

        const __m256 a_s = _mm256_mul_ps(_mm256_cvtepi32_ps(cov_i), v_src_alpha_div255);
        __m256i* d_ptr = reinterpret_cast<__m256i*>(dst_rgba + i * kBytesPerPx);
        const __m256i d_px = _mm256_loadu_si256(d_ptr);

        const __m256 dr_f = _mm256_cvtepi32_ps(_mm256_and_si256(d_px, v_mask_ff));
        const __m256 dg_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(d_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const __m256 db_f = _mm256_cvtepi32_ps(
            _mm256_and_si256(_mm256_srli_epi32(d_px, static_cast<int>(kBlueShift)), v_mask_ff));
        const __m256 da_f = _mm256_cvtepi32_ps(
            _mm256_srli_epi32(d_px, static_cast<int>(kOpaqueAlphaShift)));

        const __m256 a_d = _mm256_mul_ps(da_f, v_inv_255);
        const __m256 inv = _mm256_mul_ps(a_d, _mm256_sub_ps(v_one, a_s));
        const __m256 out_a = _mm256_add_ps(a_s, inv);
        const __m256 safe_den = _mm256_max_ps(out_a, v_eps);
        const __m256 inv_out_a = _mm256_div_ps(v_one, safe_den);

        const __m256 out_r = _mm256_mul_ps(
            _mm256_add_ps(_mm256_mul_ps(v_sr, a_s), _mm256_mul_ps(dr_f, inv)), inv_out_a);
        const __m256 out_g = _mm256_mul_ps(
            _mm256_add_ps(_mm256_mul_ps(v_sg, a_s), _mm256_mul_ps(dg_f, inv)), inv_out_a);
        const __m256 out_b = _mm256_mul_ps(
            _mm256_add_ps(_mm256_mul_ps(v_sb, a_s), _mm256_mul_ps(db_f, inv)), inv_out_a);
        const __m256 out_a_c = _mm256_mul_ps(out_a, v_255);

        __m256i res = pack_rgba_8lanes(out_r, out_g, out_b, out_a_c);
        const __m256i skip_mask = _mm256_castps_si256(_mm256_cmp_ps(a_s, v_eps, _CMP_LE_OQ));
        const __m256i opaque_mask = _mm256_castps_si256(_mm256_cmp_ps(a_s, v_opaque, _CMP_GE_OQ));
        res = _mm256_blendv_epi8(res, v_opaque_px, opaque_mask);
        res = _mm256_blendv_epi8(res, d_px, skip_mask);
        _mm256_storeu_si256(d_ptr, res);
    }

    for (; i < pixel_count; ++i) {
        const uint8_t a = coverage_u8[i];
        if (a > 0U) {
            blend_pixel_scalar(dst_rgba + i * kBytesPerPx, src, static_cast<float>(a) / max_c);
        }
    }
}

#elif defined(__aarch64__) && !defined(_MSC_VER)

void neon_blend_solid_span(uint8_t* dst_rgba,
                           size_t pixel_count,
                           GravityCssColor src,
                           float coverage) noexcept {
    if (dst_rgba == nullptr || pixel_count == 0U) {
        return;
    }
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float a_s = (static_cast<float>(src.a) / max_c) * std::clamp(coverage, 0.0F, 1.0F);
    if (a_s <= kAlphaEps) {
        return;
    }

    size_t i = 0U;
    constexpr size_t kLanes = static_cast<size_t>(GRAVITY_RASTER_SIMD_LANES_NEON);
    constexpr size_t kBytesPerPx = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);

    if (a_s >= kOpaqueThreshold) {
        const uint32_t packed = static_cast<uint32_t>(src.r) |
                                (static_cast<uint32_t>(src.g) << kGreenShift) |
                                (static_cast<uint32_t>(src.b) << kBlueShift) |
                                (static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) << kOpaqueAlphaShift);
        const uint32x4_t v_fill = vdupq_n_u32(packed);
        for (; i + kLanes <= pixel_count; i += kLanes) {
            vst1q_u32(reinterpret_cast<uint32_t*>(dst_rgba + i * kBytesPerPx), v_fill);
        }
        for (; i < pixel_count; ++i) {
            uint8_t* d = dst_rgba + i * kBytesPerPx;
            d[0] = src.r;
            d[1] = src.g;
            d[2] = src.b;
            d[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        }
        return;
    }

    const float32x4_t v_as = vdupq_n_f32(a_s);
    const float32x4_t v_one_minus_as = vdupq_n_f32(1.0F - a_s);
    const float32x4_t v_inv_255 = vdupq_n_f32(1.0F / max_c);
    const float32x4_t v_255 = vdupq_n_f32(max_c);
    const float32x4_t v_one = vdupq_n_f32(1.0F);
    const float32x4_t v_sr_as = vdupq_n_f32(static_cast<float>(src.r) * a_s);
    const float32x4_t v_sg_as = vdupq_n_f32(static_cast<float>(src.g) * a_s);
    const float32x4_t v_sb_as = vdupq_n_f32(static_cast<float>(src.b) * a_s);
    const uint32x4_t v_mask_ff = vdupq_n_u32(kChannelMask);

    for (; i + kLanes <= pixel_count; i += kLanes) {
        uint32_t* ptr = reinterpret_cast<uint32_t*>(dst_rgba + i * kBytesPerPx);
        const uint32x4_t d_px = vld1q_u32(ptr);

        const float32x4_t dr_f = vcvtq_f32_u32(vandq_u32(d_px, v_mask_ff));
        const float32x4_t dg_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(d_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const float32x4_t db_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(d_px, static_cast<int>(kBlueShift)), v_mask_ff));
        const float32x4_t da_f =
            vcvtq_f32_u32(vshrq_n_u32(d_px, static_cast<int>(kOpaqueAlphaShift)));

        const float32x4_t a_d = vmulq_f32(da_f, v_inv_255);
        const float32x4_t inv = vmulq_f32(a_d, v_one_minus_as);
        const float32x4_t out_a = vaddq_f32(v_as, inv);
        const float32x4_t inv_out_a = vdivq_f32(v_one, out_a);

        const float32x4_t out_r = vmulq_f32(vmlaq_f32(v_sr_as, dr_f, inv), inv_out_a);
        const float32x4_t out_g = vmulq_f32(vmlaq_f32(v_sg_as, dg_f, inv), inv_out_a);
        const float32x4_t out_b = vmulq_f32(vmlaq_f32(v_sb_as, db_f, inv), inv_out_a);
        const float32x4_t out_a_c = vmulq_f32(out_a, v_255);

        vst1q_u32(ptr, pack_rgba_4lanes(out_r, out_g, out_b, out_a_c));
    }

    for (; i < pixel_count; ++i) {
        blend_pixel_scalar(dst_rgba + i * kBytesPerPx, src, coverage);
    }
}

void neon_blend_rgba_span(uint8_t* dst_rgba,
                          const uint8_t* src_rgba,
                          size_t pixel_count,
                          float coverage_scale) noexcept {
    if (dst_rgba == nullptr || src_rgba == nullptr || pixel_count == 0U) {
        return;
    }
    const float cov = std::clamp(coverage_scale, 0.0F, 1.0F);
    if (cov <= kAlphaEps) {
        return;
    }

    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float32x4_t v_inv_255 = vdupq_n_f32(1.0F / max_c);
    const float32x4_t v_255 = vdupq_n_f32(max_c);
    const float32x4_t v_cov = vdupq_n_f32(cov);
    const float32x4_t v_one = vdupq_n_f32(1.0F);
    const float32x4_t v_eps = vdupq_n_f32(kAlphaEps);
    const float32x4_t v_opaque = vdupq_n_f32(kOpaqueThreshold);
    const uint32x4_t v_mask_ff = vdupq_n_u32(kChannelMask);
    const uint32x4_t v_alpha_ff =
        vdupq_n_u32(static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) << kOpaqueAlphaShift);

    size_t i = 0U;
    constexpr size_t kLanes = static_cast<size_t>(GRAVITY_RASTER_SIMD_LANES_NEON);
    constexpr size_t kBytesPerPx = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);

    for (; i + kLanes <= pixel_count; i += kLanes) {
        const uint32x4_t s_px = vld1q_u32(reinterpret_cast<const uint32_t*>(src_rgba + i * kBytesPerPx));
        const uint32x4_t sa_i = vshrq_n_u32(s_px, static_cast<int>(kOpaqueAlphaShift));
        if (vmaxvq_u32(sa_i) == 0U) {
            continue;
        }

        const float32x4_t a_s = vmulq_f32(vmulq_f32(vcvtq_f32_u32(sa_i), v_inv_255), v_cov);
        uint32_t* d_ptr = reinterpret_cast<uint32_t*>(dst_rgba + i * kBytesPerPx);
        const uint32x4_t d_px = vld1q_u32(d_ptr);

        const float32x4_t sr_f = vcvtq_f32_u32(vandq_u32(s_px, v_mask_ff));
        const float32x4_t sg_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(s_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const float32x4_t sb_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(s_px, static_cast<int>(kBlueShift)), v_mask_ff));

        const float32x4_t dr_f = vcvtq_f32_u32(vandq_u32(d_px, v_mask_ff));
        const float32x4_t dg_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(d_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const float32x4_t db_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(d_px, static_cast<int>(kBlueShift)), v_mask_ff));
        const float32x4_t da_f =
            vcvtq_f32_u32(vshrq_n_u32(d_px, static_cast<int>(kOpaqueAlphaShift)));

        const float32x4_t a_d = vmulq_f32(da_f, v_inv_255);
        const float32x4_t inv = vmulq_f32(a_d, vsubq_f32(v_one, a_s));
        const float32x4_t out_a = vaddq_f32(a_s, inv);
        const float32x4_t safe_den = vmaxq_f32(out_a, v_eps);
        const float32x4_t inv_out_a = vdivq_f32(v_one, safe_den);

        const float32x4_t out_r =
            vmulq_f32(vmlaq_f32(vmulq_f32(sr_f, a_s), dr_f, inv), inv_out_a);
        const float32x4_t out_g =
            vmulq_f32(vmlaq_f32(vmulq_f32(sg_f, a_s), dg_f, inv), inv_out_a);
        const float32x4_t out_b =
            vmulq_f32(vmlaq_f32(vmulq_f32(sb_f, a_s), db_f, inv), inv_out_a);
        const float32x4_t out_a_c = vmulq_f32(out_a, v_255);

        uint32x4_t res = pack_rgba_4lanes(out_r, out_g, out_b, out_a_c);
        const uint32x4_t zero_mask = vcleq_f32(out_a, v_eps);
        const uint32x4_t opaque_mask = vcgeq_f32(a_s, v_opaque);
        const uint32x4_t skip_mask = vcleq_f32(a_s, v_eps);

        res = vbicq_u32(res, zero_mask);
        res = vbslq_u32(opaque_mask, vorrq_u32(s_px, v_alpha_ff), res);
        res = vbslq_u32(skip_mask, d_px, res);
        vst1q_u32(d_ptr, res);
    }

    for (; i < pixel_count; ++i) {
        const uint8_t* sp = src_rgba + i * kBytesPerPx;
        if (sp[3] == 0U) {
            continue;
        }
        const GravityCssColor col{sp[0], sp[1], sp[2], sp[3]};
        blend_pixel_scalar(dst_rgba + i * kBytesPerPx, col, cov);
    }
}

void neon_blend_alpha_mask_span(uint8_t* dst_rgba,
                                const uint8_t* coverage_u8,
                                size_t pixel_count,
                                GravityCssColor src) noexcept {
    if (dst_rgba == nullptr || coverage_u8 == nullptr || pixel_count == 0U || src.a == 0U) {
        return;
    }

    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float src_alpha = static_cast<float>(src.a) / max_c;
    const float32x4_t v_src_alpha_div255 = vdupq_n_f32(src_alpha / max_c);
    const float32x4_t v_inv_255 = vdupq_n_f32(1.0F / max_c);
    const float32x4_t v_255 = vdupq_n_f32(max_c);
    const float32x4_t v_one = vdupq_n_f32(1.0F);
    const float32x4_t v_eps = vdupq_n_f32(kAlphaEps);
    const float32x4_t v_opaque = vdupq_n_f32(kOpaqueThreshold);
    const float32x4_t v_sr = vdupq_n_f32(static_cast<float>(src.r));
    const float32x4_t v_sg = vdupq_n_f32(static_cast<float>(src.g));
    const float32x4_t v_sb = vdupq_n_f32(static_cast<float>(src.b));
    const uint32x4_t v_mask_ff = vdupq_n_u32(kChannelMask);
    const uint32_t packed_opaque =
        static_cast<uint32_t>(src.r) |
        (static_cast<uint32_t>(src.g) << kGreenShift) |
        (static_cast<uint32_t>(src.b) << kBlueShift) |
        (static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX) << kOpaqueAlphaShift);
    const uint32x4_t v_opaque_px = vdupq_n_u32(packed_opaque);

    size_t i = 0U;
    constexpr size_t kLanes = static_cast<size_t>(GRAVITY_RASTER_SIMD_LANES_NEON);
    constexpr size_t kBytesPerPx = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);

    for (; i + kLanes <= pixel_count; i += kLanes) {
        const uint32_t c0 = coverage_u8[i + 0U];
        const uint32_t c1 = coverage_u8[i + 1U];
        const uint32_t c2 = coverage_u8[i + 2U];
        const uint32_t c3 = coverage_u8[i + 3U];
        if ((c0 | c1 | c2 | c3) == 0U) {
            continue;
        }
        const uint32_t cov_arr[4]{c0, c1, c2, c3};
        const uint32x4_t cov_i = vld1q_u32(cov_arr);
        const float32x4_t a_s = vmulq_f32(vcvtq_f32_u32(cov_i), v_src_alpha_div255);

        uint32_t* d_ptr = reinterpret_cast<uint32_t*>(dst_rgba + i * kBytesPerPx);
        const uint32x4_t d_px = vld1q_u32(d_ptr);
        const float32x4_t dr_f = vcvtq_f32_u32(vandq_u32(d_px, v_mask_ff));
        const float32x4_t dg_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(d_px, static_cast<int>(kGreenShift)), v_mask_ff));
        const float32x4_t db_f =
            vcvtq_f32_u32(vandq_u32(vshrq_n_u32(d_px, static_cast<int>(kBlueShift)), v_mask_ff));
        const float32x4_t da_f =
            vcvtq_f32_u32(vshrq_n_u32(d_px, static_cast<int>(kOpaqueAlphaShift)));

        const float32x4_t a_d = vmulq_f32(da_f, v_inv_255);
        const float32x4_t inv = vmulq_f32(a_d, vsubq_f32(v_one, a_s));
        const float32x4_t out_a = vaddq_f32(a_s, inv);
        const float32x4_t safe_den = vmaxq_f32(out_a, v_eps);
        const float32x4_t inv_out_a = vdivq_f32(v_one, safe_den);

        const float32x4_t out_r =
            vmulq_f32(vmlaq_f32(vmulq_f32(v_sr, a_s), dr_f, inv), inv_out_a);
        const float32x4_t out_g =
            vmulq_f32(vmlaq_f32(vmulq_f32(v_sg, a_s), dg_f, inv), inv_out_a);
        const float32x4_t out_b =
            vmulq_f32(vmlaq_f32(vmulq_f32(v_sb, a_s), db_f, inv), inv_out_a);
        const float32x4_t out_a_c = vmulq_f32(out_a, v_255);

        uint32x4_t res = pack_rgba_4lanes(out_r, out_g, out_b, out_a_c);
        const uint32x4_t opaque_mask = vcgeq_f32(a_s, v_opaque);
        const uint32x4_t skip_mask = vcleq_f32(a_s, v_eps);
        res = vbslq_u32(opaque_mask, v_opaque_px, res);
        res = vbslq_u32(skip_mask, d_px, res);
        vst1q_u32(d_ptr, res);
    }

    for (; i < pixel_count; ++i) {
        const uint8_t a = coverage_u8[i];
        if (a > 0U) {
            blend_pixel_scalar(dst_rgba + i * kBytesPerPx, src, static_cast<float>(a) / max_c);
        }
    }
}

#endif /* arch */

} /* namespace gravity::paint_internal */
