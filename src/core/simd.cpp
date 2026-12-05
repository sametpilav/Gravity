#include "gravity/core/simd.h"
#include "gravity/core/spec_constants.h"

#include <bit>
#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#if defined(__AVX2__)
#include <immintrin.h>
#endif
#endif

namespace {

constexpr uint8_t kAsciiHighBitMask = 0x80U;
constexpr size_t kSse2Width = 16U;
#if defined(__AVX2__)
constexpr size_t kAvx2Width = 32U;
#endif

bool is_html_data_break_scalar(uint8_t b) noexcept {
    if (b >= kAsciiHighBitMask) {
        return true;
    }
    if (b == static_cast<uint8_t>(GRAVITY_UNICODE_NULL) ||
        b == static_cast<uint8_t>(GRAVITY_UNICODE_CR) ||
        b == static_cast<uint8_t>(GRAVITY_UNICODE_AMP) ||
        b == static_cast<uint8_t>(GRAVITY_UNICODE_LESS_THAN)) {
        return true;
    }
    if (b < static_cast<uint8_t>(GRAVITY_UNICODE_SPACE) ||
        b == static_cast<uint8_t>(GRAVITY_UNICODE_MAX_ASCII)) {
        return b != static_cast<uint8_t>(GRAVITY_UNICODE_TAB) &&
               b != static_cast<uint8_t>(GRAVITY_UNICODE_LF) &&
               b != static_cast<uint8_t>(GRAVITY_UNICODE_FF);
    }
    return false;
}

} /* namespace */

extern "C" {

size_t gravity_simd_find_first_of4(const uint8_t* data,
                                   size_t length,
                                   uint8_t c0,
                                   uint8_t c1,
                                   uint8_t c2,
                                   uint8_t c3) {
    if (data == nullptr || length == 0U) {
        return length;
    }
    size_t i = 0U;

#if defined(__AVX2__) && (defined(__x86_64__) || defined(_M_X64))
    const __m256i v0 = _mm256_set1_epi8(static_cast<char>(c0));
    const __m256i v1 = _mm256_set1_epi8(static_cast<char>(c1));
    const __m256i v2 = _mm256_set1_epi8(static_cast<char>(c2));
    const __m256i v3 = _mm256_set1_epi8(static_cast<char>(c3));
    while (i + kAvx2Width <= length) {
        const __m256i chunk = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
        const __m256i m01 = _mm256_or_si256(_mm256_cmpeq_epi8(chunk, v0), _mm256_cmpeq_epi8(chunk, v1));
        const __m256i m23 = _mm256_or_si256(_mm256_cmpeq_epi8(chunk, v2), _mm256_cmpeq_epi8(chunk, v3));
        const uint32_t mask = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_or_si256(m01, m23)));
        if (mask != 0U) {
            return i + static_cast<size_t>(std::countr_zero(mask));
        }
        i += kAvx2Width;
    }
#endif

#if defined(__x86_64__) || defined(_M_X64)
    const __m128i s0 = _mm_set1_epi8(static_cast<char>(c0));
    const __m128i s1 = _mm_set1_epi8(static_cast<char>(c1));
    const __m128i s2 = _mm_set1_epi8(static_cast<char>(c2));
    const __m128i s3 = _mm_set1_epi8(static_cast<char>(c3));
    while (i + kSse2Width <= length) {
        const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
        const __m128i m01 = _mm_or_si128(_mm_cmpeq_epi8(chunk, s0), _mm_cmpeq_epi8(chunk, s1));
        const __m128i m23 = _mm_or_si128(_mm_cmpeq_epi8(chunk, s2), _mm_cmpeq_epi8(chunk, s3));
        const uint32_t mask = static_cast<uint32_t>(_mm_movemask_epi8(_mm_or_si128(m01, m23)));
        if (mask != 0U) {
            return i + static_cast<size_t>(std::countr_zero(mask));
        }
        i += kSse2Width;
    }
#endif

    while (i < length) {
        const uint8_t b = data[i];
        if (b == c0 || b == c1 || b == c2 || b == c3) {
            return i;
        }
        ++i;
    }
    return length;
}

size_t gravity_simd_find_non_ascii(const uint8_t* data, size_t length) {
    if (data == nullptr || length == 0U) {
        return length;
    }
    size_t i = 0U;

#if defined(__AVX2__) && (defined(__x86_64__) || defined(_M_X64))
    while (i + kAvx2Width <= length) {
        const __m256i chunk = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
        const uint32_t mask = static_cast<uint32_t>(_mm256_movemask_epi8(chunk));
        if (mask != 0U) {
            return i + static_cast<size_t>(std::countr_zero(mask));
        }
        i += kAvx2Width;
    }
#endif

#if defined(__x86_64__) || defined(_M_X64)
    while (i + kSse2Width <= length) {
        const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
        const uint32_t mask = static_cast<uint32_t>(_mm_movemask_epi8(chunk));
        if (mask != 0U) {
            return i + static_cast<size_t>(std::countr_zero(mask));
        }
        i += kSse2Width;
    }
#endif

    while (i < length) {
        if ((data[i] & kAsciiHighBitMask) != 0U) {
            return i;
        }
        ++i;
    }
    return length;
}

size_t gravity_simd_scan_ascii_html_text(const uint8_t* data, size_t length) {
    if (data == nullptr || length == 0U) {
        return length;
    }
    size_t i = 0U;

#if defined(__x86_64__) || defined(_M_X64)
    /* Signed comparison trick: ASCII [0x20..0x7F] has signed value >= 0x20;
     * bytes < 0x20 (controls) OR >= 0x80 (negative signed int8_t) satisfy chunk < 0x20. */
    const __m128i space_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_SPACE));
    const __m128i amp_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_AMP));
    const __m128i lt_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_LESS_THAN));
    const __m128i tab_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_TAB));
    const __m128i lf_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_LF));
    const __m128i ff_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_FF));
    const __m128i del_vec = _mm_set1_epi8(static_cast<char>(GRAVITY_UNICODE_MAX_ASCII));

    while (i + kSse2Width <= length) {
        const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
        const __m128i lt_space = _mm_cmplt_epi8(chunk, space_vec);
        const __m128i safe_ws = _mm_or_si128(
            _mm_cmpeq_epi8(chunk, tab_vec),
            _mm_or_si128(_mm_cmpeq_epi8(chunk, lf_vec), _mm_cmpeq_epi8(chunk, ff_vec)));
        const __m128i bad_ctrl_or_non_ascii =
            _mm_or_si128(_mm_andnot_si128(safe_ws, lt_space), _mm_cmpeq_epi8(chunk, del_vec));
        const __m128i special = _mm_or_si128(_mm_cmpeq_epi8(chunk, amp_vec), _mm_cmpeq_epi8(chunk, lt_vec));
        const uint32_t mask =
            static_cast<uint32_t>(_mm_movemask_epi8(_mm_or_si128(bad_ctrl_or_non_ascii, special)));
        if (mask != 0U) {
            return i + static_cast<size_t>(std::countr_zero(mask));
        }
        i += kSse2Width;
    }
#endif

    while (i < length) {
        if (is_html_data_break_scalar(data[i])) {
            return i;
        }
        ++i;
    }
    return length;
}

} /* extern "C" */
