#ifndef GRAVITY_CORE_SIMD_H
#define GRAVITY_CORE_SIMD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * SIMD / SWAR byte-scanning primitives.
 * All routines are guaranteed observationally identical to scalar byte scans.
 */
size_t gravity_simd_find_first_of4(const uint8_t* data,
                                   size_t length,
                                   uint8_t c0,
                                   uint8_t c1,
                                   uint8_t c2,
                                   uint8_t c3);

size_t gravity_simd_find_non_ascii(const uint8_t* data, size_t length);

/**
 * Scans ASCII plain text in HTML Data state: stops at any byte in
 * {0x00, 0x0D, '&', '<'} or any byte >= 0x80 or control byte (< 0x20 except '\t', '\n', '\f').
 */
size_t gravity_simd_scan_ascii_html_text(const uint8_t* data, size_t length);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_SIMD_H */
