#ifndef GRAVITY_ENCODING_ENCODING_H
#define GRAVITY_ENCODING_ENCODING_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityEncodingId {
    GRAVITY_ENC_UNKNOWN = 0,
    GRAVITY_ENC_UTF8,
    GRAVITY_ENC_UTF16LE,
    GRAVITY_ENC_UTF16BE,
    GRAVITY_ENC_REPLACEMENT,
    GRAVITY_ENC_X_USER_DEFINED,
    GRAVITY_ENC_IBM866,
    GRAVITY_ENC_ISO_8859_2,
    GRAVITY_ENC_ISO_8859_3,
    GRAVITY_ENC_ISO_8859_4,
    GRAVITY_ENC_ISO_8859_5,
    GRAVITY_ENC_ISO_8859_6,
    GRAVITY_ENC_ISO_8859_7,
    GRAVITY_ENC_ISO_8859_8,
    GRAVITY_ENC_ISO_8859_8_I,
    GRAVITY_ENC_ISO_8859_10,
    GRAVITY_ENC_ISO_8859_13,
    GRAVITY_ENC_ISO_8859_14,
    GRAVITY_ENC_ISO_8859_15,
    GRAVITY_ENC_ISO_8859_16,
    GRAVITY_ENC_KOI8_R,
    GRAVITY_ENC_KOI8_U,
    GRAVITY_ENC_MACINTOSH,
    GRAVITY_ENC_WINDOWS_874,
    GRAVITY_ENC_WINDOWS_1250,
    GRAVITY_ENC_WINDOWS_1251,
    GRAVITY_ENC_WINDOWS_1252,
    GRAVITY_ENC_WINDOWS_1253,
    GRAVITY_ENC_WINDOWS_1254,
    GRAVITY_ENC_WINDOWS_1255,
    GRAVITY_ENC_WINDOWS_1256,
    GRAVITY_ENC_WINDOWS_1257,
    GRAVITY_ENC_WINDOWS_1258,
    GRAVITY_ENC_X_MAC_CYRILLIC,
    GRAVITY_ENC_GBK,
    GRAVITY_ENC_GB18030,
    GRAVITY_ENC_BIG5,
    GRAVITY_ENC_EUC_JP,
    GRAVITY_ENC_ISO_2022_JP,
    GRAVITY_ENC_SHIFT_JIS,
    GRAVITY_ENC_EUC_KR
} GravityEncodingId;

typedef enum GravityDecodeErrorMode {
    GRAVITY_DECODE_REPLACEMENT = 0,
    GRAVITY_DECODE_FATAL = 1
} GravityDecodeErrorMode;

typedef enum GravityEncodingConfidence {
    GRAVITY_CONFIDENCE_TENTATIVE = 0,
    GRAVITY_CONFIDENCE_CERTAIN = 1,
    GRAVITY_CONFIDENCE_IRRELEVANT = 2
} GravityEncodingConfidence;

typedef struct GravitySniffResult {
    GravityEncodingId encoding;
    GravityEncodingConfidence confidence;
    size_t bom_bytes_to_skip;
} GravitySniffResult;

typedef struct GravityDecoder GravityDecoder;

GravityEncodingId gravity_encoding_from_label(const char* label, size_t len);
const char* gravity_encoding_name(GravityEncodingId enc);

/**
 * Extract an encoding from a Content-Type header or meta content attribute value
 * per WHATWG HTML 13.2.3.2 ("extracting a character encoding from a meta element").
 */
GravityEncodingId gravity_encoding_extract_from_content_type(const char* value, size_t len);

/**
 * Determine the character encoding (WHATWG HTML 13.2.3.2):
 * 1. BOM sniff
 * 2. Optional transport_label (e.g. HTTP Content-Type charset)
 * 3. Prescan up to 1024 bytes for <meta charset> / <meta http-equiv="content-type">
 * 4. Fallback encoding (defaults to GRAVITY_ENC_WINDOWS_1252 if UNKNOWN)
 */
GravitySniffResult gravity_encoding_sniff_html(const uint8_t* bytes,
                                               size_t length,
                                               GravityStrSpan transport_label,
                                               GravityEncodingId fallback);

typedef struct GravityDecoderOptions {
    GravityDecodeErrorMode mode;
    bool ignore_bom;
} GravityDecoderOptions;

GravityDecoder* gravity_decoder_create(GravityEncodingId enc,
                                       GravityDecodeErrorMode mode,
                                       const GravityAllocator* allocator);
GravityDecoder* gravity_decoder_create_ex(GravityEncodingId enc,
                                          const GravityDecoderOptions* opts,
                                          const GravityAllocator* allocator);
void gravity_decoder_destroy(GravityDecoder* decoder);
void gravity_decoder_reset(GravityDecoder* decoder, GravityEncodingId enc);

/**
 * WHATWG Encoding §7 TextEncoder: encode WTF-8/UTF-8 or scalar code points to canonical UTF-8,
 * replacing lone surrogates or invalid units with U+FFFD.
 */
GravityStatus gravity_encode_utf8(const char* wtf8_or_utf8,
                                  size_t len,
                                  const GravityAllocator* allocator,
                                  GravityOwnedBuffer* out_utf8);
GravityStatus gravity_encode_codepoints_utf8(const uint32_t* cps,
                                             size_t count,
                                             const GravityAllocator* allocator,
                                             GravityOwnedBuffer* out_utf8);

/**
 * WHATWG Encoding §4.3 "get an output encoding":
 * returns UTF-8 for replacement, UTF-16LE, UTF-16BE, or unknown.
 */
GravityEncodingId gravity_encoding_get_output_encoding(GravityEncodingId enc);

typedef struct GravityEncodeOptions {
    bool html_error_mode;           /* Emit decimal "&#<cp>;" on unrepresentable code point */
    bool url_query_percent_errors;  /* Emit "%26%23<cp>%3B" instead of literal "&#<cp>;" */
} GravityEncodeOptions;

/**
 * Encodes a UTF-8 input string into the target encoding per WHATWG Encoding.
 * Used for TextEncoder, URL query percent-encoding overrides, and form submissions.
 */
GravityStatus gravity_encode_string(GravityEncodingId enc,
                                    const char* utf8,
                                    size_t utf8_len,
                                    GravityEncodeOptions options,
                                    const GravityAllocator* allocator,
                                    GravityOwnedBuffer* out_bytes);

/**
 * Decode chunk into normalized UTF-8 bytes appended to a caller buffer or returned
 * in out_utf8 (caller frees out_utf8 with gravity_owned_buffer_free).
 */
GravityStatus gravity_decode_all_to_utf8(GravityEncodingId enc,
                                         GravityDecodeErrorMode mode,
                                         const uint8_t* input,
                                         size_t input_len,
                                         const GravityAllocator* allocator,
                                         GravityOwnedBuffer* out_utf8);

GravityStatus gravity_decoder_feed(GravityDecoder* decoder,
                                   const uint8_t* chunk,
                                   size_t chunk_len,
                                   bool is_eof,
                                   uint8_t** out_utf8_buf,
                                   size_t* out_utf8_len,
                                   size_t* out_utf8_cap);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ENCODING_ENCODING_H */
