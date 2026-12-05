#include "gravity/encoding/encoding.h"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

namespace {

#include "generated_encodings.inc"

constexpr size_t kUtf8BomLen = 3U;
constexpr size_t kUtf16BomLen = 2U;
constexpr uint8_t kUtf8Bom0 = 0xEFU;
constexpr uint8_t kUtf8Bom1 = 0xBBU;
constexpr uint8_t kUtf8Bom2 = 0xBFU;
constexpr uint8_t kUtf16BeBom0 = 0xFEU;
constexpr uint8_t kUtf16BeBom1 = 0xFFU;
constexpr uint8_t kUtf16LeBom0 = 0xFFU;
constexpr uint8_t kUtf16LeBom1 = 0xFEU;

constexpr uint8_t kAsciiHighMask = 0x80U;
constexpr uint8_t kUtf8ContLowerDefault = 0x80U;
constexpr uint8_t kUtf8ContUpperDefault = 0xBFU;
constexpr uint32_t kXUserDefinedBase = 0xF780U;
constexpr uint32_t kUtf16HighSurrogateMin = 0xD800U;
constexpr uint32_t kUtf16HighSurrogateMax = 0xDBFFU;
constexpr uint32_t kUtf16LowSurrogateMin = 0xDC00U;
constexpr uint32_t kUtf16LowSurrogateMax = 0xDFFFU;
constexpr uint32_t kUtf16SupplementaryBase = 0x10000U;
constexpr uint32_t kUtf16SurrogateShift = 10U;
constexpr uint32_t kUtf16SurrogateMask = 0x3FFU;
constexpr size_t kPrescanMaxAttrs = 64U;

bool is_ascii_whitespace(uint8_t b) noexcept {
    return b == static_cast<uint8_t>(GRAVITY_UNICODE_TAB) ||
           b == static_cast<uint8_t>(GRAVITY_UNICODE_LF) ||
           b == static_cast<uint8_t>(GRAVITY_UNICODE_FF) ||
           b == static_cast<uint8_t>(GRAVITY_UNICODE_CR) ||
           b == static_cast<uint8_t>(GRAVITY_UNICODE_SPACE);
}

bool is_ascii_alpha(uint8_t b) noexcept {
    return (b >= static_cast<uint8_t>('A') && b <= static_cast<uint8_t>('Z')) ||
           (b >= static_cast<uint8_t>('a') && b <= static_cast<uint8_t>('z'));
}

uint8_t ascii_lower(uint8_t b) noexcept {
    if (b >= static_cast<uint8_t>('A') && b <= static_cast<uint8_t>('Z')) {
        return static_cast<uint8_t>(b + (static_cast<uint8_t>('a') - static_cast<uint8_t>('A')));
    }
    return b;
}

int compare_ascii_lower_to_literal(const char* a, size_t a_len, const char* b_lower, size_t b_len) noexcept {
    const size_t min_len = a_len < b_len ? a_len : b_len;
    for (size_t i = 0U; i < min_len; ++i) {
        const uint8_t ca = ascii_lower(static_cast<uint8_t>(a[i]));
        const uint8_t cb = static_cast<uint8_t>(b_lower[i]);
        if (ca < cb) {
            return -1;
        }
        if (ca > cb) {
            return 1;
        }
    }
    if (a_len < b_len) {
        return -1;
    }
    if (a_len > b_len) {
        return 1;
    }
    return 0;
}

bool eq_ascii_ci(const uint8_t* a, size_t a_len, const char* b_lower) noexcept {
    const size_t b_len = std::strlen(b_lower);
    if (a_len != b_len) {
        return false;
    }
    for (size_t i = 0U; i < a_len; ++i) {
        if (ascii_lower(a[i]) != static_cast<uint8_t>(b_lower[i])) {
            return false;
        }
    }
    return true;
}

struct PrescanAttr {
    size_t name_start;
    size_t name_len;
    size_t val_start;
    size_t val_len;
};

/**
 * WHATWG HTML 13.2.3.2 "get an attribute" during byte-stream prescan.
 */
bool prescan_get_attribute(const uint8_t* bytes,
                           size_t limit,
                           size_t* pos,
                           PrescanAttr* out_attr) noexcept {
    while (*pos < limit && (is_ascii_whitespace(bytes[*pos]) || bytes[*pos] == static_cast<uint8_t>('/'))) {
        *pos += 1U;
    }
    if (*pos >= limit || bytes[*pos] == static_cast<uint8_t>('>')) {
        return false;
    }

    const size_t name_start = *pos;
    while (*pos < limit) {
        const uint8_t b = bytes[*pos];
        if (b == static_cast<uint8_t>('=') && *pos > name_start) {
            break;
        }
        if (is_ascii_whitespace(b) || b == static_cast<uint8_t>('/') || b == static_cast<uint8_t>('>')) {
            break;
        }
        *pos += 1U;
    }
    const size_t name_len = *pos - name_start;

    while (*pos < limit && is_ascii_whitespace(bytes[*pos])) {
        *pos += 1U;
    }

    size_t val_start = *pos;
    size_t val_len = 0U;
    if (*pos < limit && bytes[*pos] == static_cast<uint8_t>('=')) {
        *pos += 1U;
        while (*pos < limit && is_ascii_whitespace(bytes[*pos])) {
            *pos += 1U;
        }
        if (*pos < limit) {
            const uint8_t q = bytes[*pos];
            if (q == static_cast<uint8_t>('"') || q == static_cast<uint8_t>('\'')) {
                *pos += 1U;
                val_start = *pos;
                while (*pos < limit && bytes[*pos] != q) {
                    *pos += 1U;
                }
                if (*pos >= limit) {
                    /* Unterminated quoted attribute value inside prescan window: fail prescan tag */
                    *pos = limit;
                    out_attr->name_start = name_start;
                    out_attr->name_len = name_len;
                    out_attr->val_start = 0U;
                    out_attr->val_len = 0U;
                    return false;
                }
                val_len = *pos - val_start;
                *pos += 1U;
            } else {
                val_start = *pos;
                while (*pos < limit && !is_ascii_whitespace(bytes[*pos]) &&
                       bytes[*pos] != static_cast<uint8_t>('>')) {
                    *pos += 1U;
                }
                if (*pos >= limit) {
                    return false;
                }
                val_len = *pos - val_start;
            }
        }
    }

    out_attr->name_start = name_start;
    out_attr->name_len = name_len;
    out_attr->val_start = val_start;
    out_attr->val_len = val_len;
    return true;
}

const uint32_t* find_single_byte_table(GravityEncodingId enc) noexcept {
    for (size_t i = 0U; i < kSingleByteTableCount; ++i) {
        if (kSingleByteTables[i].id == enc) {
            return kSingleByteTables[i].high_map;
        }
    }
    return nullptr;
}

bool append_utf8_cp(uint32_t cp,
                    const GravityAllocator* alloc,
                    uint8_t** buf,
                    size_t* len,
                    size_t* cap) {
    uint8_t encoded[GRAVITY_UTF8_MAX_BYTES_PER_CHAR]{};
    size_t n = 0U;
    if (cp <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_ASCII)) {
        encoded[0] = static_cast<uint8_t>(cp);
        n = 1U;
    } else if (cp < static_cast<uint32_t>(GRAVITY_UTF8_THREE_BYTE_MIN)) {
        encoded[0] = static_cast<uint8_t>(0xC0U | (cp >> 6U));
        encoded[1] = static_cast<uint8_t>(0x80U | (cp & 0x3FU));
        n = 2U;
    } else if (cp < static_cast<uint32_t>(GRAVITY_UTF8_FOUR_BYTE_MIN)) {
        encoded[0] = static_cast<uint8_t>(0xE0U | (cp >> 12U));
        encoded[1] = static_cast<uint8_t>(0x80U | ((cp >> 6U) & 0x3FU));
        encoded[2] = static_cast<uint8_t>(0x80U | (cp & 0x3FU));
        n = 3U;
    } else if (cp <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) {
        encoded[0] = static_cast<uint8_t>(0xF0U | (cp >> 18U));
        encoded[1] = static_cast<uint8_t>(0x80U | ((cp >> 12U) & 0x3FU));
        encoded[2] = static_cast<uint8_t>(0x80U | ((cp >> 6U) & 0x3FU));
        encoded[3] = static_cast<uint8_t>(0x80U | (cp & 0x3FU));
        n = 4U;
    } else {
        return false;
    }

    size_t needed = 0U;
    if (!gravity_checked_add_size(*len, n, &needed)) {
        return false;
    }
    if (needed > *cap) {
        size_t new_cap = *cap == 0U ? 256U : *cap;
        while (new_cap < needed) {
            size_t doubled = 0U;
            if (!gravity_checked_mul_size(new_cap, 2U, &doubled)) {
                return false;
            }
            new_cap = doubled;
        }
        auto* grown = static_cast<uint8_t*>(
            gravity_realloc_aligned(alloc, *buf, *cap, new_cap, alignof(uint8_t)));
        if (grown == nullptr) {
            return false;
        }
        *buf = grown;
        *cap = new_cap;
    }
    std::memcpy(*buf + *len, encoded, n);
    *len += n;
    return true;
}

} /* namespace */

struct GravityDecoder {
    GravityEncodingId encoding;
    GravityDecodeErrorMode mode;
    const GravityAllocator* allocator;
    bool ignore_bom;
    bool bom_seen;
    uint8_t utf8_bom_stage;
    /* UTF-8 state per WHATWG Encoding 8.1 */
    uint32_t utf8_code_point;
    uint8_t utf8_bytes_seen;
    uint8_t utf8_bytes_needed;
    uint8_t utf8_lower_boundary;
    uint8_t utf8_upper_boundary;
    /* UTF-16 state */
    bool utf16_have_lead_byte;
    uint8_t utf16_lead_byte;
    uint16_t utf16_lead_surrogate;
    /* replacement decoder flag */
    bool replacement_error_emitted;
#ifdef GRAVITY_HAVE_CJK_ENCODINGS
    /* Multi-byte CJK decoder state per WHATWG Encoding 9-12 */
    uint8_t cjk_lead;
    uint8_t gb18030_first;
    uint8_t gb18030_second;
    uint8_t gb18030_third;
    bool eucjp_jis0212;
    uint8_t iso2022_state;
    bool iso2022_output;
#endif
};

extern "C" {

GravityEncodingId gravity_encoding_from_label(const char* label, size_t len) {
    if (label == nullptr) {
        return GRAVITY_ENC_UNKNOWN;
    }
    size_t start = 0U;
    while (start < len && is_ascii_whitespace(static_cast<uint8_t>(label[start]))) {
        ++start;
    }
    size_t end = len;
    while (end > start && is_ascii_whitespace(static_cast<uint8_t>(label[end - 1U]))) {
        --end;
    }
    if (start >= end) {
        return GRAVITY_ENC_UNKNOWN;
    }
    const char* trimmed = label + start;
    const size_t trimmed_len = end - start;

    size_t lo = 0U;
    size_t hi = kWhatwgLabelCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        const int cmp = compare_ascii_lower_to_literal(
            trimmed, trimmed_len, kWhatwgLabels[mid].label, kWhatwgLabels[mid].label_len);
        if (cmp == 0) {
            return kWhatwgLabels[mid].id;
        }
        if (cmp < 0) {
            hi = mid;
        } else {
            lo = mid + 1U;
        }
    }
    return GRAVITY_ENC_UNKNOWN;
}

const char* gravity_encoding_name(GravityEncodingId enc) {
    switch (enc) {
        case GRAVITY_ENC_UNKNOWN: return "unknown";
        case GRAVITY_ENC_UTF8: return "UTF-8";
        case GRAVITY_ENC_UTF16LE: return "UTF-16LE";
        case GRAVITY_ENC_UTF16BE: return "UTF-16BE";
        case GRAVITY_ENC_REPLACEMENT: return "replacement";
        case GRAVITY_ENC_X_USER_DEFINED: return "x-user-defined";
        case GRAVITY_ENC_IBM866: return "IBM866";
        case GRAVITY_ENC_ISO_8859_2: return "ISO-8859-2";
        case GRAVITY_ENC_ISO_8859_3: return "ISO-8859-3";
        case GRAVITY_ENC_ISO_8859_4: return "ISO-8859-4";
        case GRAVITY_ENC_ISO_8859_5: return "ISO-8859-5";
        case GRAVITY_ENC_ISO_8859_6: return "ISO-8859-6";
        case GRAVITY_ENC_ISO_8859_7: return "ISO-8859-7";
        case GRAVITY_ENC_ISO_8859_8: return "ISO-8859-8";
        case GRAVITY_ENC_ISO_8859_8_I: return "ISO-8859-8-I";
        case GRAVITY_ENC_ISO_8859_10: return "ISO-8859-10";
        case GRAVITY_ENC_ISO_8859_13: return "ISO-8859-13";
        case GRAVITY_ENC_ISO_8859_14: return "ISO-8859-14";
        case GRAVITY_ENC_ISO_8859_15: return "ISO-8859-15";
        case GRAVITY_ENC_ISO_8859_16: return "ISO-8859-16";
        case GRAVITY_ENC_KOI8_R: return "KOI8-R";
        case GRAVITY_ENC_KOI8_U: return "KOI8-U";
        case GRAVITY_ENC_MACINTOSH: return "macintosh";
        case GRAVITY_ENC_WINDOWS_874: return "windows-874";
        case GRAVITY_ENC_WINDOWS_1250: return "windows-1250";
        case GRAVITY_ENC_WINDOWS_1251: return "windows-1251";
        case GRAVITY_ENC_WINDOWS_1252: return "windows-1252";
        case GRAVITY_ENC_WINDOWS_1253: return "windows-1253";
        case GRAVITY_ENC_WINDOWS_1254: return "windows-1254";
        case GRAVITY_ENC_WINDOWS_1255: return "windows-1255";
        case GRAVITY_ENC_WINDOWS_1256: return "windows-1256";
        case GRAVITY_ENC_WINDOWS_1257: return "windows-1257";
        case GRAVITY_ENC_WINDOWS_1258: return "windows-1258";
        case GRAVITY_ENC_X_MAC_CYRILLIC: return "x-mac-cyrillic";
        case GRAVITY_ENC_GBK: return "GBK";
        case GRAVITY_ENC_GB18030: return "gb18030";
        case GRAVITY_ENC_BIG5: return "Big5";
        case GRAVITY_ENC_EUC_JP: return "EUC-JP";
        case GRAVITY_ENC_ISO_2022_JP: return "ISO-2022-JP";
        case GRAVITY_ENC_SHIFT_JIS: return "Shift_JIS";
        case GRAVITY_ENC_EUC_KR: return "EUC-KR";
    }
    return "unknown";
}

GravityEncodingId gravity_encoding_extract_from_content_type(const char* value, size_t len) {
    if (value == nullptr || len == 0U) {
        return GRAVITY_ENC_UNKNOWN;
    }
    const char kCharsetLiteral[] = "charset";
    constexpr size_t kCharsetLen = 7U;
    size_t pos = 0U;

    while (pos < len) {
        /* Find ASCII case-insensitive "charset" */
        bool found_charset = false;
        while (pos + kCharsetLen <= len) {
            bool match = true;
            for (size_t k = 0U; k < kCharsetLen; ++k) {
                if (ascii_lower(static_cast<uint8_t>(value[pos + k])) !=
                    static_cast<uint8_t>(kCharsetLiteral[k])) {
                    match = false;
                    break;
                }
            }
            if (match) {
                found_charset = true;
                pos += kCharsetLen;
                break;
            }
            ++pos;
        }
        if (!found_charset) {
            return GRAVITY_ENC_UNKNOWN;
        }
        while (pos < len && is_ascii_whitespace(static_cast<uint8_t>(value[pos]))) {
            ++pos;
        }
        if (pos >= len || value[pos] != '=') {
            continue;
        }
        ++pos;
        while (pos < len && is_ascii_whitespace(static_cast<uint8_t>(value[pos]))) {
            ++pos;
        }
        if (pos >= len) {
            return GRAVITY_ENC_UNKNOWN;
        }

        const char q = value[pos];
        if (q == '"' || q == '\'') {
            ++pos;
            const size_t start = pos;
            while (pos < len && value[pos] != q) {
                ++pos;
            }
            if (pos >= len) {
                return GRAVITY_ENC_UNKNOWN;
            }
            return gravity_encoding_from_label(value + start, pos - start);
        } else {
            const size_t start = pos;
            while (pos < len && value[pos] != ';' &&
                   !is_ascii_whitespace(static_cast<uint8_t>(value[pos]))) {
                ++pos;
            }
            return gravity_encoding_from_label(value + start, pos - start);
        }
    }
    return GRAVITY_ENC_UNKNOWN;
}

GravitySniffResult gravity_encoding_sniff_html(const uint8_t* bytes,
                                               size_t length,
                                               GravityStrSpan transport_label,
                                               GravityEncodingId fallback) {
    GravitySniffResult result{GRAVITY_ENC_UNKNOWN, GRAVITY_CONFIDENCE_TENTATIVE, 0U};

    /* 1. BOM sniffing (WHATWG HTML 13.2.3.2 step 1 / Encoding 6) */
    if (bytes != nullptr && length >= kUtf8BomLen &&
        bytes[0] == kUtf8Bom0 && bytes[1] == kUtf8Bom1 && bytes[2] == kUtf8Bom2) {
        result.encoding = GRAVITY_ENC_UTF8;
        result.confidence = GRAVITY_CONFIDENCE_CERTAIN;
        result.bom_bytes_to_skip = kUtf8BomLen;
        return result;
    }
    if (bytes != nullptr && length >= kUtf16BomLen) {
        if (bytes[0] == kUtf16BeBom0 && bytes[1] == kUtf16BeBom1) {
            result.encoding = GRAVITY_ENC_UTF16BE;
            result.confidence = GRAVITY_CONFIDENCE_CERTAIN;
            result.bom_bytes_to_skip = kUtf16BomLen;
            return result;
        }
        if (bytes[0] == kUtf16LeBom0 && bytes[1] == kUtf16LeBom1) {
            result.encoding = GRAVITY_ENC_UTF16LE;
            result.confidence = GRAVITY_CONFIDENCE_CERTAIN;
            result.bom_bytes_to_skip = kUtf16BomLen;
            return result;
        }
    }

    /* 2. Transport layer encoding */
    if (transport_label.data != nullptr && transport_label.length > 0U) {
        const GravityEncodingId transport_enc =
            gravity_encoding_from_label(transport_label.data, transport_label.length);
        if (transport_enc != GRAVITY_ENC_UNKNOWN) {
            result.encoding = transport_enc;
            result.confidence = GRAVITY_CONFIDENCE_CERTAIN;
            return result;
        }
    }

    /* 3. Prescanning up to 1024 bytes (WHATWG HTML 13.2.3.2) */
    if (bytes != nullptr && length > 0U) {
        const size_t limit =
            length < static_cast<size_t>(GRAVITY_HTML_PRESCAN_MAX_BYTES)
                ? length
                : static_cast<size_t>(GRAVITY_HTML_PRESCAN_MAX_BYTES);
        size_t pos = 0U;

        while (pos < limit) {
            if (bytes[pos] == static_cast<uint8_t>('<')) {
                if (pos + 4U <= limit &&
                    bytes[pos + 1U] == static_cast<uint8_t>('!') &&
                    bytes[pos + 2U] == static_cast<uint8_t>('-') &&
                    bytes[pos + 3U] == static_cast<uint8_t>('-')) {
                    pos += 4U;
                    bool closed = false;
                    while (pos + 3U <= limit) {
                        if (bytes[pos] == static_cast<uint8_t>('-') &&
                            bytes[pos + 1U] == static_cast<uint8_t>('-') &&
                            bytes[pos + 2U] == static_cast<uint8_t>('>')) {
                            pos += 3U;
                            closed = true;
                            break;
                        }
                        ++pos;
                    }
                    if (!closed) {
                        break;
                    }
                    continue;
                }

                if (pos + 6U <= limit &&
                    ascii_lower(bytes[pos + 1U]) == static_cast<uint8_t>('m') &&
                    ascii_lower(bytes[pos + 2U]) == static_cast<uint8_t>('e') &&
                    ascii_lower(bytes[pos + 3U]) == static_cast<uint8_t>('t') &&
                    ascii_lower(bytes[pos + 4U]) == static_cast<uint8_t>('a') &&
                    (is_ascii_whitespace(bytes[pos + 5U]) || bytes[pos + 5U] == static_cast<uint8_t>('/'))) {
                    pos += 6U;
                    bool got_pragma = false;
                    int need_pragma = -1; /* -1: null, 0: false, 1: true */
                    GravityEncodingId charset = GRAVITY_ENC_UNKNOWN;

                    const uint8_t* seen_names[kPrescanMaxAttrs]{};
                    size_t seen_lens[kPrescanMaxAttrs]{};
                    size_t seen_count = 0U;

                    PrescanAttr attr{};
                    while (prescan_get_attribute(bytes, limit, &pos, &attr)) {
                        bool duplicate = false;
                        for (size_t k = 0U; k < seen_count; ++k) {
                            if (seen_lens[k] == attr.name_len) {
                                bool eq = true;
                                for (size_t c = 0U; c < attr.name_len; ++c) {
                                    if (ascii_lower(seen_names[k][c]) !=
                                        ascii_lower(bytes[attr.name_start + c])) {
                                        eq = false;
                                        break;
                                    }
                                }
                                if (eq) {
                                    duplicate = true;
                                    break;
                                }
                            }
                        }
                        if (duplicate) {
                            continue;
                        }
                        if (seen_count < kPrescanMaxAttrs) {
                            seen_names[seen_count] = bytes + attr.name_start;
                            seen_lens[seen_count] = attr.name_len;
                            seen_count += 1U;
                        }

                        const uint8_t* nptr = bytes + attr.name_start;
                        const char* vptr = reinterpret_cast<const char*>(bytes + attr.val_start);
                        if (eq_ascii_ci(nptr, attr.name_len, "http-equiv")) {
                            if (eq_ascii_ci(bytes + attr.val_start, attr.val_len, "content-type")) {
                                got_pragma = true;
                            }
                        } else if (eq_ascii_ci(nptr, attr.name_len, "content")) {
                            const GravityEncodingId extracted =
                                gravity_encoding_extract_from_content_type(vptr, attr.val_len);
                            if (extracted != GRAVITY_ENC_UNKNOWN && charset == GRAVITY_ENC_UNKNOWN) {
                                charset = extracted;
                                need_pragma = 1;
                            }
                        } else if (eq_ascii_ci(nptr, attr.name_len, "charset")) {
                            const GravityEncodingId extracted =
                                gravity_encoding_from_label(vptr, attr.val_len);
                            if (extracted != GRAVITY_ENC_UNKNOWN) {
                                charset = extracted;
                                need_pragma = 0;
                            }
                        }
                    }

                    if (need_pragma != -1 && !(need_pragma == 1 && !got_pragma) &&
                        charset != GRAVITY_ENC_UNKNOWN) {
                        if (charset == GRAVITY_ENC_UTF16BE || charset == GRAVITY_ENC_UTF16LE) {
                            charset = GRAVITY_ENC_UTF8;
                        } else if (charset == GRAVITY_ENC_X_USER_DEFINED) {
                            charset = GRAVITY_ENC_WINDOWS_1252;
                        }
                        result.encoding = charset;
                        result.confidence = GRAVITY_CONFIDENCE_TENTATIVE;
                        return result;
                    }
                    continue;
                }

                if (pos + 2U <= limit &&
                    ((bytes[pos + 1U] == static_cast<uint8_t>('/') && pos + 2U < limit && is_ascii_alpha(bytes[pos + 2U])) ||
                     is_ascii_alpha(bytes[pos + 1U]))) {
                    ++pos;
                    while (pos < limit && !is_ascii_whitespace(bytes[pos]) &&
                           bytes[pos] != static_cast<uint8_t>('>')) {
                        ++pos;
                    }
                    PrescanAttr dummy{};
                    while (prescan_get_attribute(bytes, limit, &pos, &dummy)) {
                    }
                    continue;
                }

                if (pos + 2U <= limit &&
                    (bytes[pos + 1U] == static_cast<uint8_t>('!') ||
                     bytes[pos + 1U] == static_cast<uint8_t>('?') ||
                     bytes[pos + 1U] == static_cast<uint8_t>('/'))) {
                    pos += 2U;
                    while (pos < limit && bytes[pos] != static_cast<uint8_t>('>')) {
                        ++pos;
                    }
                    continue;
                }
            }
            ++pos;
        }
    }

    result.encoding = fallback != GRAVITY_ENC_UNKNOWN ? fallback : GRAVITY_ENC_WINDOWS_1252;
    result.confidence = GRAVITY_CONFIDENCE_TENTATIVE;
    return result;
}

GravityDecoder* gravity_decoder_create_ex(GravityEncodingId enc,
                                          const GravityDecoderOptions* opts,
                                          const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityDecoder), alignof(GravityDecoder));
    if (mem == nullptr) {
        return nullptr;
    }
    auto* dec = new (mem) GravityDecoder{};
    dec->allocator = alloc;
    dec->mode = (opts != nullptr) ? opts->mode : GRAVITY_DECODE_REPLACEMENT;
    dec->ignore_bom = (opts != nullptr) ? opts->ignore_bom : false;
    gravity_decoder_reset(dec, enc);
    return dec;
}

GravityDecoder* gravity_decoder_create(GravityEncodingId enc,
                                       GravityDecodeErrorMode mode,
                                       const GravityAllocator* allocator) {
    GravityDecoderOptions opts{};
    opts.mode = mode;
    opts.ignore_bom = false;
    return gravity_decoder_create_ex(enc, &opts, allocator);
}

void gravity_decoder_destroy(GravityDecoder* decoder) {
    if (decoder == nullptr) {
        return;
    }
    gravity_free_aligned(decoder->allocator, decoder, sizeof(GravityDecoder), alignof(GravityDecoder));
}

void gravity_decoder_reset(GravityDecoder* decoder, GravityEncodingId enc) {
    if (decoder == nullptr) {
        return;
    }
    decoder->encoding = enc;
    decoder->bom_seen = decoder->ignore_bom;
    decoder->utf8_bom_stage = 0U;
    decoder->utf8_code_point = 0U;
    decoder->utf8_bytes_seen = 0U;
    decoder->utf8_bytes_needed = 0U;
    decoder->utf8_lower_boundary = kUtf8ContLowerDefault;
    decoder->utf8_upper_boundary = kUtf8ContUpperDefault;
    decoder->utf16_have_lead_byte = false;
    decoder->utf16_lead_byte = 0U;
    decoder->utf16_lead_surrogate = 0U;
    decoder->replacement_error_emitted = false;
#ifdef GRAVITY_HAVE_CJK_ENCODINGS
    decoder->cjk_lead = 0U;
    decoder->gb18030_first = 0U;
    decoder->gb18030_second = 0U;
    decoder->gb18030_third = 0U;
    decoder->eucjp_jis0212 = false;
    decoder->iso2022_state = 0U;
    decoder->iso2022_output = false;
#endif
}

GravityStatus gravity_decoder_feed(GravityDecoder* decoder,
                                   const uint8_t* chunk,
                                   size_t chunk_len,
                                   bool is_eof,
                                   uint8_t** out_utf8_buf,
                                   size_t* out_utf8_len,
                                   size_t* out_utf8_cap) {
    if (decoder == nullptr || out_utf8_buf == nullptr || out_utf8_len == nullptr ||
        out_utf8_cap == nullptr || (chunk == nullptr && chunk_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    const GravityAllocator* alloc = decoder->allocator;
    const GravityEncodingId enc = decoder->encoding;

    if (enc == GRAVITY_ENC_UTF8) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (!decoder->bom_seen && decoder->utf8_bytes_needed == 0U) {
                if (decoder->utf8_bom_stage == 0U) {
                    if (b == 0xEFU) {
                        decoder->utf8_bom_stage = 1U;
                        continue;
                    }
                    decoder->bom_seen = true;
                } else if (decoder->utf8_bom_stage == 1U) {
                    if (b == 0xBBU) {
                        decoder->utf8_bom_stage = 2U;
                        continue;
                    }
                    decoder->bom_seen = true;
                    decoder->utf8_bom_stage = 0U;
                    decoder->utf8_bytes_needed = 2U;
                    decoder->utf8_bytes_seen = 0U;
                    decoder->utf8_code_point = 0x0FU;
                    decoder->utf8_lower_boundary = kUtf8ContLowerDefault;
                    decoder->utf8_upper_boundary = kUtf8ContUpperDefault;
                    --i;
                    continue;
                } else if (decoder->utf8_bom_stage == 2U) {
                    decoder->bom_seen = true;
                    decoder->utf8_bom_stage = 0U;
                    if (b == 0xBFU) {
                        continue;
                    }
                    decoder->utf8_bytes_needed = 2U;
                    decoder->utf8_bytes_seen = 1U;
                    decoder->utf8_code_point = (0x0FU << 6U) | 0x3BU;
                    decoder->utf8_lower_boundary = kUtf8ContLowerDefault;
                    decoder->utf8_upper_boundary = kUtf8ContUpperDefault;
                    --i;
                    continue;
                }
            }
            if (decoder->utf8_bytes_needed == 0U) {
                if (b <= static_cast<uint8_t>(GRAVITY_UNICODE_MAX_ASCII)) {
                    if (!append_utf8_cp(b, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                        return GRAVITY_ERR_OOM;
                    }
                } else if (b >= 0xC2U && b <= 0xDFU) {
                    decoder->utf8_bytes_needed = 1U;
                    decoder->utf8_code_point = static_cast<uint32_t>(b & 0x1FU);
                } else if (b >= 0xE0U && b <= 0xEFU) {
                    if (b == 0xE0U) {
                        decoder->utf8_lower_boundary = 0xA0U;
                    } else if (b == 0xEDU) {
                        decoder->utf8_upper_boundary = 0x9FU;
                    }
                    decoder->utf8_bytes_needed = 2U;
                    decoder->utf8_code_point = static_cast<uint32_t>(b & 0x0FU);
                } else if (b >= 0xF0U && b <= 0xF4U) {
                    if (b == 0xF0U) {
                        decoder->utf8_lower_boundary = 0x90U;
                    } else if (b == 0xF4U) {
                        decoder->utf8_upper_boundary = 0x8FU;
                    }
                    decoder->utf8_bytes_needed = 3U;
                    decoder->utf8_code_point = static_cast<uint32_t>(b & 0x07U);
                } else {
                    if (decoder->mode == GRAVITY_DECODE_FATAL) {
                        return GRAVITY_ERR_DECODE_FATAL;
                    }
                    if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                        return GRAVITY_ERR_OOM;
                    }
                }
            } else {
                if (b < decoder->utf8_lower_boundary || b > decoder->utf8_upper_boundary) {
                    decoder->utf8_code_point = 0U;
                    decoder->utf8_bytes_seen = 0U;
                    decoder->utf8_bytes_needed = 0U;
                    decoder->utf8_lower_boundary = kUtf8ContLowerDefault;
                    decoder->utf8_upper_boundary = kUtf8ContUpperDefault;
                    if (decoder->mode == GRAVITY_DECODE_FATAL) {
                        return GRAVITY_ERR_DECODE_FATAL;
                    }
                    if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                        return GRAVITY_ERR_OOM;
                    }
                    --i; /* Reprocess current byte per WHATWG Encoding 8.1 */
                    continue;
                }
                decoder->utf8_lower_boundary = kUtf8ContLowerDefault;
                decoder->utf8_upper_boundary = kUtf8ContUpperDefault;
                decoder->utf8_code_point = (decoder->utf8_code_point << 6U) | static_cast<uint32_t>(b & 0x3FU);
                decoder->utf8_bytes_seen += 1U;
                if (decoder->utf8_bytes_seen == decoder->utf8_bytes_needed) {
                    const uint32_t cp = decoder->utf8_code_point;
                    decoder->utf8_code_point = 0U;
                    decoder->utf8_bytes_seen = 0U;
                    decoder->utf8_bytes_needed = 0U;
                    if (!append_utf8_cp(cp, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                        return GRAVITY_ERR_OOM;
                    }
                }
            }
        }
        if (is_eof && decoder->utf8_bom_stage != 0U) {
            decoder->utf8_bom_stage = 0U;
            decoder->bom_seen = true;
            if (decoder->mode == GRAVITY_DECODE_FATAL) {
                return GRAVITY_ERR_DECODE_FATAL;
            }
            if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                return GRAVITY_ERR_OOM;
            }
        }
        if (is_eof && decoder->utf8_bytes_needed != 0U) {
            decoder->utf8_bytes_needed = 0U;
            decoder->utf8_bytes_seen = 0U;
            decoder->utf8_code_point = 0U;
            decoder->utf8_lower_boundary = kUtf8ContLowerDefault;
            decoder->utf8_upper_boundary = kUtf8ContUpperDefault;
            if (decoder->mode == GRAVITY_DECODE_FATAL) {
                return GRAVITY_ERR_DECODE_FATAL;
            }
            if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                return GRAVITY_ERR_OOM;
            }
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_UTF16BE || enc == GRAVITY_ENC_UTF16LE) {
        const bool is_be = (enc == GRAVITY_ENC_UTF16BE);
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (!decoder->utf16_have_lead_byte) {
                decoder->utf16_lead_byte = b;
                decoder->utf16_have_lead_byte = true;
                continue;
            }
            decoder->utf16_have_lead_byte = false;
            const uint16_t code_unit =
                is_be ? static_cast<uint16_t>((static_cast<uint16_t>(decoder->utf16_lead_byte) << 8U) | b)
                      : static_cast<uint16_t>((static_cast<uint16_t>(b) << 8U) | decoder->utf16_lead_byte);

            if (!decoder->bom_seen) {
                decoder->bom_seen = true;
                if (code_unit == 0xFEFFU) {
                    continue;
                }
            }

            if (decoder->utf16_lead_surrogate != 0U) {
                const uint16_t lead = decoder->utf16_lead_surrogate;
                decoder->utf16_lead_surrogate = 0U;
                if (code_unit >= kUtf16LowSurrogateMin && code_unit <= kUtf16LowSurrogateMax) {
                    const uint32_t cp =
                        kUtf16SupplementaryBase +
                        ((static_cast<uint32_t>(lead & kUtf16SurrogateMask) << kUtf16SurrogateShift) |
                         static_cast<uint32_t>(code_unit & kUtf16SurrogateMask));
                    if (!append_utf8_cp(cp, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                        return GRAVITY_ERR_OOM;
                    }
                    continue;
                }
                if (decoder->mode == GRAVITY_DECODE_FATAL) {
                    return GRAVITY_ERR_DECODE_FATAL;
                }
                if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                    return GRAVITY_ERR_OOM;
                }
                /* Fall through to process current code_unit as unpaired */
            }

            if (code_unit >= kUtf16HighSurrogateMin && code_unit <= kUtf16HighSurrogateMax) {
                decoder->utf16_lead_surrogate = code_unit;
                continue;
            }
            if (code_unit >= kUtf16LowSurrogateMin && code_unit <= kUtf16LowSurrogateMax) {
                if (decoder->mode == GRAVITY_DECODE_FATAL) {
                    return GRAVITY_ERR_DECODE_FATAL;
                }
                if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                    return GRAVITY_ERR_OOM;
                }
                continue;
            }
            if (!append_utf8_cp(code_unit, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                return GRAVITY_ERR_OOM;
            }
        }
        if (is_eof && (decoder->utf16_have_lead_byte || decoder->utf16_lead_surrogate != 0U)) {
            decoder->utf16_have_lead_byte = false;
            decoder->utf16_lead_surrogate = 0U;
            if (decoder->mode == GRAVITY_DECODE_FATAL) {
                return GRAVITY_ERR_DECODE_FATAL;
            }
            if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                return GRAVITY_ERR_OOM;
            }
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_REPLACEMENT) {
        if (chunk_len > 0U && !decoder->replacement_error_emitted) {
            decoder->replacement_error_emitted = true;
            if (decoder->mode == GRAVITY_DECODE_FATAL) {
                return GRAVITY_ERR_DECODE_FATAL;
            }
            if (!append_utf8_cp(GRAVITY_UNICODE_REPLACEMENT, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                return GRAVITY_ERR_OOM;
            }
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_X_USER_DEFINED) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            const uint32_t cp = (b < kAsciiHighMask)
                                    ? static_cast<uint32_t>(b)
                                    : (kXUserDefinedBase + static_cast<uint32_t>(b - kAsciiHighMask));
            if (!append_utf8_cp(cp, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                return GRAVITY_ERR_OOM;
            }
        }
        return GRAVITY_OK;
    }

    const uint32_t* sb_table = find_single_byte_table(enc);
    if (sb_table != nullptr) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (b < kAsciiHighMask) {
                if (!append_utf8_cp(b, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                    return GRAVITY_ERR_OOM;
                }
            } else {
                const uint32_t cp = sb_table[b - kAsciiHighMask];
                if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT) &&
                    decoder->mode == GRAVITY_DECODE_FATAL) {
                    return GRAVITY_ERR_DECODE_FATAL;
                }
                if (!append_utf8_cp(cp, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
                    return GRAVITY_ERR_OOM;
                }
            }
        }
        return GRAVITY_OK;
    }

#ifdef GRAVITY_HAVE_CJK_ENCODINGS
    auto emit_cp = [&](uint32_t cp) -> GravityStatus {
        if (!append_utf8_cp(cp, alloc, out_utf8_buf, out_utf8_len, out_utf8_cap)) {
            return GRAVITY_ERR_OOM;
        }
        return GRAVITY_OK;
    };
    auto emit_err = [&]() -> GravityStatus {
        if (decoder->mode == GRAVITY_DECODE_FATAL) {
            return GRAVITY_ERR_DECODE_FATAL;
        }
        return emit_cp(GRAVITY_UNICODE_REPLACEMENT);
    };
    auto find_ptr = [](const WhatwgPointerEntry* tbl, size_t cnt, uint32_t ptr) noexcept -> uint32_t {
        size_t lo = 0U;
        size_t hi = cnt;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2U;
            if (tbl[mid].pointer == ptr) return tbl[mid].code_point;
            if (tbl[mid].pointer < ptr) lo = mid + 1U;
            else hi = mid;
        }
        return static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
    };

    if (enc == GRAVITY_ENC_GBK || enc == GRAVITY_ENC_GB18030) {
        const bool is_gbk = (enc == GRAVITY_ENC_GBK);
        uint8_t replay[4] = {};
        size_t replay_head = 0U;
        size_t replay_len = 0U;
        size_t i = 0U;
        while (replay_head < replay_len || i < chunk_len) {
            const uint8_t b = (replay_head < replay_len) ? replay[replay_head++] : chunk[i++];
            if (replay_head == replay_len) {
                replay_head = 0U;
                replay_len = 0U;
            }
            if (decoder->gb18030_third != 0U) {
                const uint8_t first = decoder->gb18030_first;
                const uint8_t second = decoder->gb18030_second;
                const uint8_t third = decoder->gb18030_third;
                decoder->gb18030_first = 0U;
                decoder->gb18030_second = 0U;
                decoder->gb18030_third = 0U;
                if (b < 0x30U || b > 0x39U) {
                    const GravityStatus es = emit_err();
                    if (es != GRAVITY_OK) return es;
                    replay[0] = second;
                    replay[1] = third;
                    replay[2] = b;
                    replay_head = 0U;
                    replay_len = 3U;
                    continue;
                }
                const uint32_t ptr =
                    ((static_cast<uint32_t>(first - 0x81U) * 10U + (second - 0x30U)) * 126U +
                     (third - 0x81U)) * 10U + (b - 0x30U);
                uint32_t cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
                if (ptr == 7457U) {
                    cp = 0xE7C7U;
                } else if (!((ptr > 39419U && ptr < 189000U) || ptr > 1237575U)) {
                    size_t lo = 0U;
                    size_t hi = kIdxGb18030RangesCount;
                    while (lo + 1U < hi) {
                        const size_t mid = lo + (hi - lo) / 2U;
                        if (kIdxGb18030Ranges[mid].pointer <= ptr) lo = mid;
                        else hi = mid;
                    }
                    if (kIdxGb18030RangesCount > 0U && kIdxGb18030Ranges[lo].pointer <= ptr) {
                        cp = kIdxGb18030Ranges[lo].code_point + (ptr - kIdxGb18030Ranges[lo].pointer);
                    }
                }
                const GravityStatus s = (cp == static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT))
                                            ? emit_err()
                                            : emit_cp(cp);
                if (s != GRAVITY_OK) return s;
                continue;
            }
            if (decoder->gb18030_second != 0U) {
                if (b >= 0x81U && b <= 0xFEU) {
                    decoder->gb18030_third = b;
                    continue;
                }
                const uint8_t second = decoder->gb18030_second;
                decoder->gb18030_first = 0U;
                decoder->gb18030_second = 0U;
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                replay[0] = second;
                replay[1] = b;
                replay_head = 0U;
                replay_len = 2U;
                continue;
            }
            if (decoder->gb18030_first != 0U) {
                const uint8_t first = decoder->gb18030_first;
                if (b >= 0x30U && b <= 0x39U) {
                    decoder->gb18030_second = b;
                    continue;
                }
                decoder->gb18030_first = 0U;
                uint32_t ptr = UINT32_MAX;
                if ((b >= 0x40U && b <= 0x7EU) || (b >= 0x80U && b <= 0xFEU)) {
                    const uint32_t off = (b < 0x7FU) ? 0x40U : 0x41U;
                    ptr = static_cast<uint32_t>(first - 0x81U) * 190U + (b - off);
                }
                if (ptr != UINT32_MAX) {
                    const uint32_t cp = find_ptr(kIdxGb18030, kIdxGb18030Count, ptr);
                    if (cp != static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT)) {
                        const GravityStatus cs = emit_cp(cp);
                        if (cs != GRAVITY_OK) return cs;
                        continue;
                    }
                }
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                if (b < 0x80U) {
                    const GravityStatus as = emit_cp(b);
                    if (as != GRAVITY_OK) return as;
                }
                continue;
            }
            if (b < 0x80U) {
                const GravityStatus as = emit_cp(b);
                if (as != GRAVITY_OK) return as;
            } else if (b == 0x80U) {
                const GravityStatus gs = is_gbk ? emit_cp(0x20ACU) : emit_cp(0x20ACU);
                if (gs != GRAVITY_OK) return gs;
            } else if (b >= 0x81U && b <= 0xFEU) {
                decoder->gb18030_first = b;
            } else {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
            }
        }
        if (is_eof && (decoder->gb18030_first != 0U || decoder->gb18030_second != 0U ||
                       decoder->gb18030_third != 0U)) {
            decoder->gb18030_first = 0U;
            decoder->gb18030_second = 0U;
            decoder->gb18030_third = 0U;
            return emit_err();
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_BIG5) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (decoder->cjk_lead != 0U) {
                const uint8_t lead = decoder->cjk_lead;
                decoder->cjk_lead = 0U;
                const uint32_t off = (b < 0x7FU) ? 0x40U : 0x62U;
                if ((b >= 0x40U && b <= 0x7EU) || (b >= 0xA1U && b <= 0xFEU)) {
                    const uint32_t ptr = static_cast<uint32_t>(lead - 0x81U) * 157U + (b - off);
                    if (ptr == 1133U || ptr == 1135U || ptr == 1164U || ptr == 1166U) {
                        const uint32_t c1 = (ptr < 1150U) ? 0x00CAU : 0x00EAU;
                        const uint32_t c2 = (ptr == 1133U || ptr == 1164U) ? 0x0304U : 0x030CU;
                        if (emit_cp(c1) != GRAVITY_OK || emit_cp(c2) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                        continue;
                    }
                    const uint32_t cp = find_ptr(kIdxBig5, kIdxBig5Count, ptr);
                    if (cp != static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT)) {
                        if (emit_cp(cp) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                        continue;
                    }
                }
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                if (b < 0x80U && emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                continue;
            }
            if (b < 0x80U) {
                if (emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
            } else if (b >= 0x81U && b <= 0xFEU) {
                decoder->cjk_lead = b;
            } else {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
            }
        }
        if (is_eof && decoder->cjk_lead != 0U) {
            decoder->cjk_lead = 0U;
            return emit_err();
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_EUC_JP) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (decoder->cjk_lead == 0x8EU && b >= 0xA1U && b <= 0xDFU) {
                decoder->cjk_lead = 0U;
                if (emit_cp(0xFF61U - 0xA1U + b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                continue;
            }
            if (decoder->cjk_lead == 0x8FU && b >= 0xA1U && b <= 0xFEU) {
                decoder->eucjp_jis0212 = true;
                decoder->cjk_lead = b;
                continue;
            }
            if (decoder->cjk_lead != 0U) {
                const uint8_t lead = decoder->cjk_lead;
                decoder->cjk_lead = 0U;
                const bool j12 = decoder->eucjp_jis0212;
                decoder->eucjp_jis0212 = false;
                if (lead >= 0xA1U && lead <= 0xFEU && b >= 0xA1U && b <= 0xFEU) {
                    const uint32_t ptr = static_cast<uint32_t>(lead - 0xA1U) * 94U + (b - 0xA1U);
                    const uint32_t cp = j12 ? find_ptr(kIdxJis0212, kIdxJis0212Count, ptr)
                                            : find_ptr(kIdxJis0208, kIdxJis0208Count, ptr);
                    if (cp != static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT)) {
                        if (emit_cp(cp) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                        continue;
                    }
                }
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                if (b < 0x80U && emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                continue;
            }
            if (b < 0x80U) {
                if (emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
            } else if (b == 0x8EU || b == 0x8FU || (b >= 0xA1U && b <= 0xFEU)) {
                decoder->cjk_lead = b;
            } else {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
            }
        }
        if (is_eof && decoder->cjk_lead != 0U) {
            decoder->cjk_lead = 0U;
            decoder->eucjp_jis0212 = false;
            return emit_err();
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_ISO_2022_JP) {
        /* iso2022_state: 0=ASCII, 1=Roman, 2=Katakana, 3=Lead, 4=Trail, 5=EscStart, 6=EscDollar, 7=EscParen */
        uint8_t replay[2] = {};
        size_t replay_head = 0U;
        size_t replay_len = 0U;
        size_t i = 0U;
        while (replay_head < replay_len || i < chunk_len) {
            const uint8_t b = (replay_head < replay_len) ? replay[replay_head++] : chunk[i++];
            if (replay_head == replay_len) {
                replay_head = 0U;
                replay_len = 0U;
            }
            if (decoder->iso2022_state == 5U) {
                if (b == '(') {
                    decoder->iso2022_state = 7U;
                    continue;
                }
                if (b == '$') {
                    decoder->iso2022_state = 6U;
                    continue;
                }
                decoder->iso2022_state = 0U;
                decoder->iso2022_output = false;
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                replay[0] = b;
                replay_head = 0U;
                replay_len = 1U;
                continue;
            }
            if (decoder->iso2022_state == 6U || decoder->iso2022_state == 7U) {
                const bool is_dollar = (decoder->iso2022_state == 6U);
                uint8_t next_state = 0U;
                bool matched = false;
                if (is_dollar && (b == '@' || b == 'B')) {
                    next_state = 3U;
                    matched = true;
                } else if (!is_dollar && b == 'B') {
                    next_state = 0U;
                    matched = true;
                } else if (!is_dollar && b == 'J') {
                    next_state = 1U;
                    matched = true;
                } else if (!is_dollar && b == 'I') {
                    next_state = 2U;
                    matched = true;
                }
                if (matched) {
                    decoder->iso2022_state = next_state;
                    const bool prev_output = decoder->iso2022_output;
                    decoder->iso2022_output = true;
                    if (prev_output) {
                        const GravityStatus es = emit_err();
                        if (es != GRAVITY_OK) return es;
                    }
                    continue;
                }
                decoder->iso2022_state = 0U;
                decoder->iso2022_output = false;
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                replay[0] = is_dollar ? static_cast<uint8_t>('$') : static_cast<uint8_t>('(');
                replay[1] = b;
                replay_head = 0U;
                replay_len = 2U;
                continue;
            }
            if (decoder->iso2022_state == 4U) {
                if (b == 0x1BU) {
                    decoder->iso2022_state = 5U;
                    decoder->cjk_lead = 0U;
                    decoder->iso2022_output = false;
                    const GravityStatus es = emit_err();
                    if (es != GRAVITY_OK) return es;
                    continue;
                }
                const uint8_t lead = decoder->cjk_lead;
                decoder->cjk_lead = 0U;
                decoder->iso2022_state = 3U;
                decoder->iso2022_output = false;
                if (b >= 0x21U && b <= 0x7EU && lead >= 0x21U && lead <= 0x7EU) {
                    const uint32_t ptr = static_cast<uint32_t>(lead - 0x21U) * 94U + (b - 0x21U);
                    const uint32_t cp = find_ptr(kIdxJis0208, kIdxJis0208Count, ptr);
                    if (cp != static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT)) {
                        if (emit_cp(cp) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                        continue;
                    }
                }
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                continue;
            }
            if (b == 0x1BU) {
                decoder->iso2022_state = 5U;
                decoder->cjk_lead = 0U;
                continue;
            }
            if (decoder->iso2022_state == 3U) {
                if (b == 0x0AU) {
                    decoder->iso2022_state = 0U;
                    decoder->iso2022_output = false;
                    if (emit_cp(0x0AU) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                } else if (b >= 0x21U && b <= 0x7EU) {
                    decoder->cjk_lead = b;
                    decoder->iso2022_state = 4U;
                    decoder->iso2022_output = false;
                } else {
                    decoder->iso2022_output = false;
                    const GravityStatus es = emit_err();
                    if (es != GRAVITY_OK) return es;
                }
                continue;
            }
            if (decoder->iso2022_state == 2U) {
                decoder->iso2022_output = false;
                if (b >= 0x21U && b <= 0x5FU) {
                    const uint32_t cp =
                        find_ptr(kIdxIso2022JpKatakana, kIdxIso2022JpKatakanaCount, b - 0x21U);
                    if (emit_cp(cp) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                } else {
                    const GravityStatus es = emit_err();
                    if (es != GRAVITY_OK) return es;
                }
                continue;
            }
            decoder->iso2022_output = false;
            if (b == 0x0EU || b == 0x0FU) {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                continue;
            }
            if (decoder->iso2022_state == 1U) {
                if (b == 0x5CU) {
                    if (emit_cp(0x00A5U) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                    continue;
                }
                if (b == 0x7EU) {
                    if (emit_cp(0x203EU) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                    continue;
                }
            }
            if (b < 0x80U) {
                if (emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
            } else {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
            }
        }
        if (is_eof && (decoder->iso2022_state >= 4U)) {
            const uint8_t st_prev = decoder->iso2022_state;
            decoder->iso2022_state = 0U;
            decoder->cjk_lead = 0U;
            decoder->iso2022_output = false;
            const GravityStatus es = emit_err();
            if (es != GRAVITY_OK) return es;
            if (st_prev == 6U || st_prev == 7U) {
                if (emit_cp(st_prev == 6U ? '$' : '(') != GRAVITY_OK) return GRAVITY_ERR_OOM;
            }
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_SHIFT_JIS) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (decoder->cjk_lead != 0U) {
                const uint8_t lead = decoder->cjk_lead;
                decoder->cjk_lead = 0U;
                const uint32_t off = (b < 0x7FU) ? 0x40U : 0x41U;
                const uint32_t l_off = (lead < 0xA0U) ? 0x81U : 0xC1U;
                if ((b >= 0x40U && b <= 0x7EU) || (b >= 0x80U && b <= 0xFCU)) {
                    const uint32_t ptr = static_cast<uint32_t>(lead - l_off) * 188U + (b - off);
                    const uint32_t cp = (ptr >= 8836U && ptr <= 10715U)
                                            ? (0xE000U - 8836U + ptr)
                                            : find_ptr(kIdxJis0208, kIdxJis0208Count, ptr);
                    if (cp != static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT)) {
                        if (emit_cp(cp) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                        continue;
                    }
                }
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                if (b < 0x80U && emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                continue;
            }
            if (b <= 0x80U) {
                if (emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
            } else if (b >= 0xA1U && b <= 0xDFU) {
                if (emit_cp(0xFF61U - 0xA1U + b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
            } else if ((b >= 0x81U && b <= 0x9FU) || (b >= 0xE0U && b <= 0xFCU)) {
                decoder->cjk_lead = b;
            } else {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
            }
        }
        if (is_eof && decoder->cjk_lead != 0U) {
            decoder->cjk_lead = 0U;
            return emit_err();
        }
        return GRAVITY_OK;
    }

    if (enc == GRAVITY_ENC_EUC_KR) {
        for (size_t i = 0U; i < chunk_len; ++i) {
            const uint8_t b = chunk[i];
            if (decoder->cjk_lead != 0U) {
                const uint8_t lead = decoder->cjk_lead;
                decoder->cjk_lead = 0U;
                if (b >= 0x41U && b <= 0xFEU) {
                    const uint32_t ptr = static_cast<uint32_t>(lead - 0x81U) * 190U + (b - 0x41U);
                    const uint32_t cp = find_ptr(kIdxEucKr, kIdxEucKrCount, ptr);
                    if (cp != static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT)) {
                        if (emit_cp(cp) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                        continue;
                    }
                }
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
                if (b < 0x80U && emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
                continue;
            }
            if (b < 0x80U) {
                if (emit_cp(b) != GRAVITY_OK) return GRAVITY_ERR_OOM;
            } else if (b >= 0x81U && b <= 0xFEU) {
                decoder->cjk_lead = b;
            } else {
                const GravityStatus es = emit_err();
                if (es != GRAVITY_OK) return es;
            }
        }
        if (is_eof && decoder->cjk_lead != 0U) {
            decoder->cjk_lead = 0U;
            return emit_err();
        }
        return GRAVITY_OK;
    }
#endif

    return GRAVITY_ERR_UNSUPPORTED_ENCODING;
}

GravityStatus gravity_decode_all_to_utf8(GravityEncodingId enc,
                                         GravityDecodeErrorMode mode,
                                         const uint8_t* input,
                                         size_t input_len,
                                         const GravityAllocator* allocator,
                                         GravityOwnedBuffer* out_utf8) {
    if (out_utf8 == nullptr || (input == nullptr && input_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    out_utf8->data = nullptr;
    out_utf8->length = 0U;
    out_utf8->capacity = 0U;
    out_utf8->allocator = alloc;

    GravityDecoder* dec = gravity_decoder_create(enc, mode, alloc);
    if (dec == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    const GravityStatus st = gravity_decoder_feed(
        dec, input, input_len, true, &out_utf8->data, &out_utf8->length, &out_utf8->capacity);
    gravity_decoder_destroy(dec);
    if (st != GRAVITY_OK) {
        gravity_owned_buffer_free(out_utf8);
        return st;
    }
    return GRAVITY_OK;
}

GravityStatus gravity_encode_utf8(const char* wtf8_or_utf8,
                                  size_t len,
                                  const GravityAllocator* allocator,
                                  GravityOwnedBuffer* out_utf8) {
    if (out_utf8 == nullptr || (wtf8_or_utf8 == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    out_utf8->data = nullptr;
    out_utf8->length = 0U;
    out_utf8->capacity = 0U;
    out_utf8->allocator = alloc;

    const auto* bytes = reinterpret_cast<const uint8_t*>(wtf8_or_utf8);
    size_t i = 0U;
    while (i < len) {
        const uint8_t b0 = bytes[i];
        uint32_t cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
        if (b0 <= static_cast<uint8_t>(GRAVITY_UNICODE_MAX_ASCII)) {
            cp = b0;
            ++i;
        } else if (b0 >= 0xC2U && b0 <= 0xDFU) {
            if (i + 1U < len && bytes[i + 1U] >= 0x80U && bytes[i + 1U] <= 0xBFU) {
                cp = (static_cast<uint32_t>(b0 & 0x1FU) << 6U) | static_cast<uint32_t>(bytes[i + 1U] & 0x3FU);
                i += 2U;
            } else {
                ++i;
            }
        } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
            const uint8_t lo = (b0 == 0xE0U) ? 0xA0U : 0x80U;
            if (i + 2U < len && bytes[i + 1U] >= lo && bytes[i + 1U] <= 0xBFU &&
                bytes[i + 2U] >= 0x80U && bytes[i + 2U] <= 0xBFU) {
                cp = (static_cast<uint32_t>(b0 & 0x0FU) << 12U) |
                     (static_cast<uint32_t>(bytes[i + 1U] & 0x3FU) << 6U) |
                     static_cast<uint32_t>(bytes[i + 2U] & 0x3FU);
                if (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MIN) &&
                    cp <= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MAX)) {
                    cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
                }
                i += 3U;
            } else if (i + 1U < len && bytes[i + 1U] >= lo && bytes[i + 1U] <= 0xBFU) {
                i += 2U;
            } else {
                ++i;
            }
        } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
            const uint8_t lo = (b0 == 0xF0U) ? 0x90U : 0x80U;
            const uint8_t hi = (b0 == 0xF4U) ? 0x8FU : 0xBFU;
            if (i + 3U < len && bytes[i + 1U] >= lo && bytes[i + 1U] <= hi &&
                bytes[i + 2U] >= 0x80U && bytes[i + 2U] <= 0xBFU &&
                bytes[i + 3U] >= 0x80U && bytes[i + 3U] <= 0xBFU) {
                cp = (static_cast<uint32_t>(b0 & 0x07U) << 18U) |
                     (static_cast<uint32_t>(bytes[i + 1U] & 0x3FU) << 12U) |
                     (static_cast<uint32_t>(bytes[i + 2U] & 0x3FU) << 6U) |
                     static_cast<uint32_t>(bytes[i + 3U] & 0x3FU);
                i += 4U;
            } else if (i + 1U < len && bytes[i + 1U] >= lo && bytes[i + 1U] <= hi) {
                if (i + 2U < len && bytes[i + 2U] >= 0x80U && bytes[i + 2U] <= 0xBFU) {
                    i += 3U;
                } else {
                    i += 2U;
                }
            } else {
                ++i;
            }
        } else {
            ++i;
        }
        if (!append_utf8_cp(cp, alloc, &out_utf8->data, &out_utf8->length, &out_utf8->capacity)) {
            gravity_owned_buffer_free(out_utf8);
            return GRAVITY_ERR_OOM;
        }
    }
    if (out_utf8->data == nullptr) {
        uint8_t* empty = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, 1U, alignof(uint8_t)));
        if (empty == nullptr) return GRAVITY_ERR_OOM;
        empty[0] = '\0';
        out_utf8->data = empty;
        out_utf8->capacity = 1U;
    }
    return GRAVITY_OK;
}

GravityStatus gravity_encode_codepoints_utf8(const uint32_t* cps,
                                             size_t count,
                                             const GravityAllocator* allocator,
                                             GravityOwnedBuffer* out_utf8) {
    if (out_utf8 == nullptr || (cps == nullptr && count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    out_utf8->data = nullptr;
    out_utf8->length = 0U;
    out_utf8->capacity = 0U;
    out_utf8->allocator = alloc;
    for (size_t i = 0U; i < count; ++i) {
        uint32_t cp = cps[i];
        if (cp > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT) ||
            (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MIN) &&
             cp <= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MAX))) {
            cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
        }
        if (!append_utf8_cp(cp, alloc, &out_utf8->data, &out_utf8->length, &out_utf8->capacity)) {
            gravity_owned_buffer_free(out_utf8);
            return GRAVITY_ERR_OOM;
        }
    }
    if (out_utf8->data == nullptr) {
        uint8_t* empty = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, 1U, alignof(uint8_t)));
        if (empty == nullptr) return GRAVITY_ERR_OOM;
        empty[0] = '\0';
        out_utf8->data = empty;
        out_utf8->capacity = 1U;
    }
    return GRAVITY_OK;
}

GravityEncodingId gravity_encoding_get_output_encoding(GravityEncodingId enc) {
    if (enc == GRAVITY_ENC_REPLACEMENT || enc == GRAVITY_ENC_UTF16LE ||
        enc == GRAVITY_ENC_UTF16BE || enc == GRAVITY_ENC_UNKNOWN) {
        return GRAVITY_ENC_UTF8;
    }
    return enc;
}

} /* extern "C" */

namespace {

constexpr uint32_t kAsciiEncodeLimit = 0x80U;
constexpr uint32_t kBig5MinEncodePtr = 5024U;
constexpr uint32_t kGbMaxTrail = 190U;
constexpr uint32_t kGbLeadBase = 0x81U;
constexpr uint32_t kGbTrailLowOffset = 0x40U;
constexpr uint32_t kGbTrailHighOffset = 0x41U;
constexpr uint32_t kGbTrailSplit = 0x3FU;
constexpr uint32_t kGb4DigitBase = 0x30U;
constexpr uint32_t kGb4RangeB2Stride = 10U * 126U;
constexpr uint32_t kGb4RangeB1Stride = 10U * 126U * 10U;
constexpr uint32_t kBig5Span = 157U;
constexpr uint32_t kBig5TrailHighOffset = 0x62U;
constexpr uint32_t kJisRowStride = 94U;
constexpr uint32_t kJisEucOffset = 0xA1U;
constexpr uint32_t kJisIso2022Offset = 0x21U;
constexpr uint32_t kSjisColStride = 188U;
constexpr uint32_t kSjisLeadBoundary = 0x1FU;
constexpr uint32_t kSjisExcludeStart = 8272U;
constexpr uint32_t kSjisExcludeEnd = 8835U;
constexpr uint32_t kIso2022So = 0x0EU;
constexpr uint32_t kIso2022Si = 0x0FU;
constexpr uint32_t kIso2022Esc = 0x1BU;
constexpr uint32_t kYenCodePoint = 0x00A5U;
constexpr uint32_t kOverlineCodePoint = 0x203EU;
constexpr uint32_t kMinusSignCodePoint = 0x2212U;
constexpr uint32_t kFullwidthHyphenCodePoint = 0xFF0DU;
constexpr uint32_t kHalfwidthKatakanaMin = 0xFF61U;
constexpr uint32_t kHalfwidthKatakanaMax = 0xFF9FU;
constexpr uint32_t kEuroCodePoint = 0x20ACU;
constexpr uint32_t kGbPuaDisallowCodePoint = 0xE5E5U;
constexpr uint32_t kGbRangeSpecialCp = 0xE7C7U;
constexpr uint32_t kGbRangeSpecialPtr = 7457U;

bool append_raw_bytes(const uint8_t* bytes,
                      size_t count,
                      const GravityAllocator* alloc,
                      uint8_t** data,
                      size_t* len,
                      size_t* cap) {
    if (count == 0U) return true;
    size_t req = 0U;
    if (!gravity_checked_add_size(*len, count + 1U, &req)) return false;
    if (req > *cap) {
        size_t new_cap = (*cap == 0U) ? 64U : *cap;
        while (new_cap < req) {
            if (!gravity_checked_mul_size(new_cap, 2U, &new_cap)) return false;
        }
        auto* nb = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, new_cap, alignof(uint8_t)));
        if (nb == nullptr) return false;
        if (*data != nullptr && *len > 0U) {
            std::memcpy(nb, *data, *len);
        }
        if (*data != nullptr) {
            gravity_free_aligned(alloc, *data, *cap, alignof(uint8_t));
        }
        *data = nb;
        *cap = new_cap;
    }
    std::memcpy(*data + *len, bytes, count);
    *len += count;
    (*data)[*len] = '\0';
    return true;
}

bool append_ncr_error(uint32_t cp,
                      bool percent_encoded,
                      const GravityAllocator* alloc,
                      uint8_t** data,
                      size_t* len,
                      size_t* cap) {
    char buf[40]{};
    const int n = percent_encoded
                      ? std::snprintf(buf, sizeof(buf), "%%26%%23%u%%3B", static_cast<unsigned>(cp))
                      : std::snprintf(buf, sizeof(buf), "&#%u;", static_cast<unsigned>(cp));
    if (n <= 0) return false;
    return append_raw_bytes(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n),
                            alloc, data, len, cap);
}

#ifdef GRAVITY_HAVE_CJK_ENCODINGS
struct InversePointerEntry {
    uint32_t cp;
    uint32_t ptr;
};

struct InverseIndexTables {
    std::vector<InversePointerEntry> gb18030;
    std::vector<InversePointerEntry> big5;
    std::vector<InversePointerEntry> jis0208;
    std::vector<InversePointerEntry> euc_kr;
};

const InverseIndexTables& get_inverse_tables() {
    static std::once_flag once;
    static InverseIndexTables* tbl = nullptr;
    std::call_once(once, []() {
        auto* built = new InverseIndexTables();
        auto build_from = [](const WhatwgPointerEntry* src, size_t n, uint32_t min_ptr,
                             std::vector<InversePointerEntry>& dst) {
            dst.reserve(n);
            for (size_t i = 0U; i < n; ++i) {
                if (src[i].pointer >= min_ptr) {
                    dst.push_back(InversePointerEntry{src[i].code_point, src[i].pointer});
                }
            }
            std::sort(dst.begin(), dst.end(),
                      [](const InversePointerEntry& a, const InversePointerEntry& b) {
                          if (a.cp != b.cp) return a.cp < b.cp;
                          return a.ptr < b.ptr;
                      });
        };
        build_from(kIdxGb18030, kIdxGb18030Count, 0U, built->gb18030);
        build_from(kIdxBig5, kIdxBig5Count, kBig5MinEncodePtr, built->big5);
        build_from(kIdxJis0208, kIdxJis0208Count, 0U, built->jis0208);
        build_from(kIdxEucKr, kIdxEucKrCount, 0U, built->euc_kr);
        tbl = built;
    });
    return *tbl;
}

bool find_first_pointer(const std::vector<InversePointerEntry>& idx,
                        uint32_t cp,
                        uint32_t* out_ptr) noexcept {
    const auto it = std::lower_bound(
        idx.begin(), idx.end(), cp,
        [](const InversePointerEntry& e, uint32_t target) { return e.cp < target; });
    if (it != idx.end() && it->cp == cp) {
        *out_ptr = it->ptr;
        return true;
    }
    return false;
}

bool find_last_pointer(const std::vector<InversePointerEntry>& idx,
                       uint32_t cp,
                       uint32_t* out_ptr) noexcept {
    auto it = std::upper_bound(
        idx.begin(), idx.end(), cp,
        [](uint32_t target, const InversePointerEntry& e) { return target < e.cp; });
    if (it != idx.begin()) {
        --it;
        if (it->cp == cp) {
            *out_ptr = it->ptr;
            return true;
        }
    }
    return false;
}

bool find_shift_jis_pointer(const std::vector<InversePointerEntry>& idx,
                            uint32_t cp,
                            uint32_t* out_ptr) noexcept {
    auto it = std::lower_bound(
        idx.begin(), idx.end(), cp,
        [](const InversePointerEntry& e, uint32_t target) { return e.cp < target; });
    for (; it != idx.end() && it->cp == cp; ++it) {
        if (it->ptr < kSjisExcludeStart || it->ptr > kSjisExcludeEnd) {
            *out_ptr = it->ptr;
            return true;
        }
    }
    return false;
}

bool find_gb18030_ranges_pointer(uint32_t cp, uint32_t* out_ptr) noexcept {
    if (cp == kGbRangeSpecialCp) {
        *out_ptr = kGbRangeSpecialPtr;
        return true;
    }
    size_t lo = 0U;
    size_t hi = kIdxGb18030RangesCount;
    while (lo + 1U < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        if (kIdxGb18030Ranges[mid].code_point <= cp) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    if (kIdxGb18030RangesCount > 0U && kIdxGb18030Ranges[lo].code_point <= cp) {
        *out_ptr = kIdxGb18030Ranges[lo].pointer + (cp - kIdxGb18030Ranges[lo].code_point);
        return true;
    }
    return false;
}
#endif /* GRAVITY_HAVE_CJK_ENCODINGS */

} /* namespace */

extern "C" {

GravityStatus gravity_encode_string(GravityEncodingId enc,
                                    const char* utf8,
                                    size_t utf8_len,
                                    GravityEncodeOptions options,
                                    const GravityAllocator* allocator,
                                    GravityOwnedBuffer* out_bytes) {
    if (out_bytes == nullptr || (utf8 == nullptr && utf8_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    *out_bytes = GravityOwnedBuffer{};
    out_bytes->allocator = alloc;

    enc = gravity_encoding_get_output_encoding(enc);
    if (enc == GRAVITY_ENC_UTF8) {
        return gravity_encode_utf8(utf8, utf8_len, alloc, out_bytes);
    }

    const WhatwgSingleByteTable* sb_table = nullptr;
    for (size_t ti = 0U; ti < kSingleByteTableCount; ++ti) {
        if (kSingleByteTables[ti].id == enc) {
            sb_table = &kSingleByteTables[ti];
            break;
        }
    }

    enum class IsoEncState : uint8_t { Ascii = 0U, Roman = 1U, Jis0208 = 2U };
    IsoEncState iso_state = IsoEncState::Ascii;

    auto emit_b = [&](const uint8_t* p, size_t n) -> bool {
        return append_raw_bytes(p, n, alloc, &out_bytes->data, &out_bytes->length,
                                &out_bytes->capacity);
    };
    auto fail_or_ncr = [&](uint32_t err_cp) -> GravityStatus {
        if (!options.html_error_mode && !options.url_query_percent_errors) {
            gravity_owned_buffer_free(out_bytes);
            return GRAVITY_ERR_SYNTAX;
        }
        if (!append_ncr_error(err_cp, options.url_query_percent_errors, alloc, &out_bytes->data,
                              &out_bytes->length, &out_bytes->capacity)) {
            gravity_owned_buffer_free(out_bytes);
            return GRAVITY_ERR_OOM;
        }
        return GRAVITY_OK;
    };

    const uint8_t* in = reinterpret_cast<const uint8_t*>(utf8);
    size_t i = 0U;
    while (i < utf8_len) {
        uint32_t cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
        const uint8_t b0 = in[i];
        if (b0 < kAsciiHighMask) {
            cp = b0;
            ++i;
        } else if (b0 >= 0xC2U && b0 <= 0xDFU && i + 1U < utf8_len &&
                   in[i + 1U] >= 0x80U && in[i + 1U] <= 0xBFU) {
            cp = (static_cast<uint32_t>(b0 & 0x1FU) << 6U) | static_cast<uint32_t>(in[i + 1U] & 0x3FU);
            i += 2U;
        } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
            const uint8_t lo = (b0 == 0xE0U) ? 0xA0U : 0x80U;
            if (i + 2U < utf8_len && in[i + 1U] >= lo && in[i + 1U] <= 0xBFU &&
                in[i + 2U] >= 0x80U && in[i + 2U] <= 0xBFU) {
                cp = (static_cast<uint32_t>(b0 & 0x0FU) << 12U) |
                     (static_cast<uint32_t>(in[i + 1U] & 0x3FU) << 6U) |
                     static_cast<uint32_t>(in[i + 2U] & 0x3FU);
                if (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MIN) &&
                    cp <= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MAX)) {
                    cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
                }
                i += 3U;
            } else {
                ++i;
            }
        } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
            const uint8_t lo = (b0 == 0xF0U) ? 0x90U : 0x80U;
            const uint8_t hi = (b0 == 0xF4U) ? 0x8FU : 0xBFU;
            if (i + 3U < utf8_len && in[i + 1U] >= lo && in[i + 1U] <= hi &&
                in[i + 2U] >= 0x80U && in[i + 2U] <= 0xBFU &&
                in[i + 3U] >= 0x80U && in[i + 3U] <= 0xBFU) {
                cp = (static_cast<uint32_t>(b0 & 0x07U) << 18U) |
                     (static_cast<uint32_t>(in[i + 1U] & 0x3FU) << 12U) |
                     (static_cast<uint32_t>(in[i + 2U] & 0x3FU) << 6U) |
                     static_cast<uint32_t>(in[i + 3U] & 0x3FU);
                i += 4U;
            } else {
                ++i;
            }
        } else {
            ++i;
        }

        if (enc == GRAVITY_ENC_ISO_2022_JP) {
#ifndef GRAVITY_HAVE_CJK_ENCODINGS
            const GravityStatus st = fail_or_ncr(cp);
            if (st != GRAVITY_OK) return st;
            continue;
#else
            const auto& inv = get_inverse_tables();
            for (;;) {
                if ((iso_state == IsoEncState::Ascii || iso_state == IsoEncState::Roman) &&
                    (cp == kIso2022So || cp == kIso2022Si || cp == kIso2022Esc)) {
                    const GravityStatus st =
                        fail_or_ncr(static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
                    if (st != GRAVITY_OK) return st;
                    break;
                }
                if (iso_state == IsoEncState::Ascii && cp < kAsciiEncodeLimit) {
                    const uint8_t b = static_cast<uint8_t>(cp);
                    if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                    break;
                }
                if (iso_state == IsoEncState::Roman &&
                    ((cp < kAsciiEncodeLimit && cp != 0x5CU && cp != 0x7EU) ||
                     cp == kYenCodePoint || cp == kOverlineCodePoint)) {
                    uint8_t b = static_cast<uint8_t>(cp);
                    if (cp == kYenCodePoint) b = 0x5CU;
                    else if (cp == kOverlineCodePoint) b = 0x7EU;
                    if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                    break;
                }
                if (cp < kAsciiEncodeLimit) {
                    const uint8_t esc_ascii[3] = {0x1BU, 0x28U, 0x42U};
                    if (!emit_b(esc_ascii, 3U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                    iso_state = IsoEncState::Ascii;
                    continue;
                }
                if (cp == kYenCodePoint || cp == kOverlineCodePoint) {
                    const uint8_t esc_roman[3] = {0x1BU, 0x28U, 0x4AU};
                    if (!emit_b(esc_roman, 3U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                    iso_state = IsoEncState::Roman;
                    continue;
                }
                uint32_t query_cp = (cp == kMinusSignCodePoint) ? kFullwidthHyphenCodePoint : cp;
                if (query_cp >= kHalfwidthKatakanaMin && query_cp <= kHalfwidthKatakanaMax) {
                    const uint32_t kat_ptr = query_cp - kHalfwidthKatakanaMin;
                    if (kat_ptr < kIdxIso2022JpKatakanaCount) {
                        query_cp = kIdxIso2022JpKatakana[kat_ptr].code_point;
                    }
                }
                uint32_t ptr = 0U;
                if (!find_first_pointer(inv.jis0208, query_cp, &ptr)) {
                    if (iso_state != IsoEncState::Ascii) {
                        const uint8_t esc_ascii[3] = {0x1BU, 0x28U, 0x42U};
                        if (!emit_b(esc_ascii, 3U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                        iso_state = IsoEncState::Ascii;
                    }
                    const GravityStatus st = fail_or_ncr(cp);
                    if (st != GRAVITY_OK) return st;
                    break;
                }
                if (iso_state != IsoEncState::Jis0208) {
                    const uint8_t esc_jis[3] = {0x1BU, 0x24U, 0x42U};
                    if (!emit_b(esc_jis, 3U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                    iso_state = IsoEncState::Jis0208;
                }
                const uint8_t pair[2] = {
                    static_cast<uint8_t>(ptr / kJisRowStride + kJisIso2022Offset),
                    static_cast<uint8_t>(ptr % kJisRowStride + kJisIso2022Offset)};
                if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                break;
            }
            continue;
#endif
        }

        if (cp < kAsciiEncodeLimit) {
            const uint8_t b = static_cast<uint8_t>(cp);
            if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
            continue;
        }

        if (enc == GRAVITY_ENC_X_USER_DEFINED) {
            if (cp >= kXUserDefinedBase && cp <= (kXUserDefinedBase + 0x7FU)) {
                const uint8_t b = static_cast<uint8_t>(cp - kXUserDefinedBase + kAsciiEncodeLimit);
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
            } else {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
            }
            continue;
        }

        if (sb_table != nullptr) {
            bool found = false;
            for (size_t idx = 0U; idx < 128U; ++idx) {
                if (sb_table->high_map[idx] == cp) {
                    const uint8_t b = static_cast<uint8_t>(kAsciiEncodeLimit + idx);
                    if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                    found = true;
                    break;
                }
            }
            if (!found) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
            }
            continue;
        }

#ifdef GRAVITY_HAVE_CJK_ENCODINGS
        const auto& inv = get_inverse_tables();
        if (enc == GRAVITY_ENC_GBK || enc == GRAVITY_ENC_GB18030) {
            const bool is_gbk = (enc == GRAVITY_ENC_GBK);
            if (cp == kGbPuaDisallowCodePoint) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
                continue;
            }
            if (is_gbk && cp == kEuroCodePoint) {
                const uint8_t b = 0x80U;
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            uint32_t ptr = 0U;
            if (find_first_pointer(inv.gb18030, cp, &ptr)) {
                const uint32_t lead = ptr / kGbMaxTrail + kGbLeadBase;
                const uint32_t trail = ptr % kGbMaxTrail;
                const uint32_t offset = trail < kGbTrailSplit ? kGbTrailLowOffset : kGbTrailHighOffset;
                const uint8_t pair[2] = {static_cast<uint8_t>(lead), static_cast<uint8_t>(trail + offset)};
                if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            if (is_gbk) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
                continue;
            }
            if (find_gb18030_ranges_pointer(cp, &ptr)) {
                const uint32_t b1 = ptr / kGb4RangeB1Stride;
                uint32_t rem = ptr % kGb4RangeB1Stride;
                const uint32_t b2 = rem / kGb4RangeB2Stride;
                rem %= kGb4RangeB2Stride;
                const uint32_t b3 = rem / 10U;
                const uint32_t b4 = rem % 10U;
                const uint8_t quad[4] = {
                    static_cast<uint8_t>(b1 + kGbLeadBase), static_cast<uint8_t>(b2 + kGb4DigitBase),
                    static_cast<uint8_t>(b3 + kGbLeadBase), static_cast<uint8_t>(b4 + kGb4DigitBase)};
                if (!emit_b(quad, 4U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            const GravityStatus st = fail_or_ncr(cp);
            if (st != GRAVITY_OK) return st;
            continue;
        }

        if (enc == GRAVITY_ENC_BIG5) {
            uint32_t ptr = 0U;
            const bool use_last =
                (cp == 0x2550U || cp == 0x255EU || cp == 0x2561U ||
                 cp == 0x256AU || cp == 0x5341U || cp == 0x5345U);
            const bool found = use_last ? find_last_pointer(inv.big5, cp, &ptr)
                                        : find_first_pointer(inv.big5, cp, &ptr);
            if (!found) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
                continue;
            }
            const uint32_t lead = ptr / kBig5Span + kGbLeadBase;
            const uint32_t trail = ptr % kBig5Span;
            const uint32_t offset = trail < kGbTrailSplit ? kGbTrailLowOffset : kBig5TrailHighOffset;
            const uint8_t pair[2] = {static_cast<uint8_t>(lead), static_cast<uint8_t>(trail + offset)};
            if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
            continue;
        }

        if (enc == GRAVITY_ENC_EUC_JP) {
            if (cp == kYenCodePoint) {
                const uint8_t b = 0x5CU;
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            if (cp == kOverlineCodePoint) {
                const uint8_t b = 0x7EU;
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            if (cp >= kHalfwidthKatakanaMin && cp <= kHalfwidthKatakanaMax) {
                const uint8_t pair[2] = {0x8EU, static_cast<uint8_t>(cp - kHalfwidthKatakanaMin + kJisEucOffset)};
                if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            const uint32_t qcp = (cp == kMinusSignCodePoint) ? kFullwidthHyphenCodePoint : cp;
            uint32_t ptr = 0U;
            if (!find_first_pointer(inv.jis0208, qcp, &ptr)) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
                continue;
            }
            const uint8_t pair[2] = {
                static_cast<uint8_t>(ptr / kJisRowStride + kJisEucOffset),
                static_cast<uint8_t>(ptr % kJisRowStride + kJisEucOffset)};
            if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
            continue;
        }

        if (enc == GRAVITY_ENC_SHIFT_JIS) {
            if (cp == kAsciiEncodeLimit) {
                const uint8_t b = 0x80U;
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            if (cp == kYenCodePoint) {
                const uint8_t b = 0x5CU;
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            if (cp == kOverlineCodePoint) {
                const uint8_t b = 0x7EU;
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            if (cp >= kHalfwidthKatakanaMin && cp <= kHalfwidthKatakanaMax) {
                const uint8_t b = static_cast<uint8_t>(cp - kHalfwidthKatakanaMin + kJisEucOffset);
                if (!emit_b(&b, 1U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
                continue;
            }
            const uint32_t qcp = (cp == kMinusSignCodePoint) ? kFullwidthHyphenCodePoint : cp;
            uint32_t ptr = 0U;
            if (!find_shift_jis_pointer(inv.jis0208, qcp, &ptr)) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
                continue;
            }
            const uint32_t lead = ptr / kSjisColStride;
            const uint32_t lead_off = lead < kSjisLeadBoundary ? kGbLeadBase : 0xC1U;
            const uint32_t trail = ptr % kSjisColStride;
            const uint32_t trail_off = trail < kGbTrailSplit ? kGbTrailLowOffset : kGbTrailHighOffset;
            const uint8_t pair[2] = {static_cast<uint8_t>(lead + lead_off),
                                     static_cast<uint8_t>(trail + trail_off)};
            if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
            continue;
        }

        if (enc == GRAVITY_ENC_EUC_KR) {
            uint32_t ptr = 0U;
            if (!find_first_pointer(inv.euc_kr, cp, &ptr)) {
                const GravityStatus st = fail_or_ncr(cp);
                if (st != GRAVITY_OK) return st;
                continue;
            }
            const uint8_t pair[2] = {
                static_cast<uint8_t>(ptr / kGbMaxTrail + kGbLeadBase),
                static_cast<uint8_t>(ptr % kGbMaxTrail + kGbTrailHighOffset)};
            if (!emit_b(pair, 2U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
            continue;
        }
#endif
        const GravityStatus st = fail_or_ncr(cp);
        if (st != GRAVITY_OK) return st;
    }

    if (enc == GRAVITY_ENC_ISO_2022_JP && iso_state != IsoEncState::Ascii) {
        const uint8_t esc_ascii[3] = {0x1BU, 0x28U, 0x42U};
        if (!emit_b(esc_ascii, 3U)) { gravity_owned_buffer_free(out_bytes); return GRAVITY_ERR_OOM; }
    }

    if (out_bytes->data == nullptr) {
        auto* empty = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, 1U, alignof(uint8_t)));
        if (empty == nullptr) return GRAVITY_ERR_OOM;
        empty[0] = '\0';
        out_bytes->data = empty;
        out_bytes->capacity = 1U;
    }
    return GRAVITY_OK;
}

} /* extern "C" */
