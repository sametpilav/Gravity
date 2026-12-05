#ifndef GRAVITY_PAINT_RASTERIZER_SIMD_INTERNAL_HPP
#define GRAVITY_PAINT_RASTERIZER_SIMD_INTERNAL_HPP

#include "gravity/css/css.h"

#include <cstddef>
#include <cstdint>

namespace gravity::paint_internal {

/* Implemented in baseline ISA translation unit (rasterizer.cpp) — safe before CPUID dispatch */
void blend_pixel_scalar(uint8_t* dst, GravityCssColor src, float coverage) noexcept;

#if defined(__x86_64__) || defined(_M_X64)
/* Compiled ONLY in AVX2 translation unit (rasterizer_simd.cpp); call ONLY when cpu_has_avx2() */
void avx2_blend_solid_span(uint8_t* dst_rgba,
                           size_t pixel_count,
                           GravityCssColor src,
                           float coverage) noexcept;

void avx2_blend_rgba_span(uint8_t* dst_rgba,
                          const uint8_t* src_rgba,
                          size_t pixel_count,
                          float coverage_scale) noexcept;

void avx2_blend_alpha_mask_span(uint8_t* dst_rgba,
                                const uint8_t* coverage_u8,
                                size_t pixel_count,
                                GravityCssColor src) noexcept;
#endif

#if defined(__aarch64__) && !defined(_MSC_VER)
void neon_blend_solid_span(uint8_t* dst_rgba,
                           size_t pixel_count,
                           GravityCssColor src,
                           float coverage) noexcept;

void neon_blend_rgba_span(uint8_t* dst_rgba,
                          const uint8_t* src_rgba,
                          size_t pixel_count,
                          float coverage_scale) noexcept;

void neon_blend_alpha_mask_span(uint8_t* dst_rgba,
                                const uint8_t* coverage_u8,
                                size_t pixel_count,
                                GravityCssColor src) noexcept;
#endif

} /* namespace gravity::paint_internal */

#endif /* GRAVITY_PAINT_RASTERIZER_SIMD_INTERNAL_HPP */
