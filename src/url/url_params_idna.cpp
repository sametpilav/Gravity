#include "url_internal.hpp"
#include "gravity/core/spec_constants.h"
#include "gravity/url/url.h"

#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::url_internal {
namespace {

constexpr uint32_t kAsciiLimit = 0x80U;
constexpr char kHexDigits[] = "0123456789ABCDEF";
constexpr uint32_t kPunycodeDigitAlphaBase = 26U;

bool is_ascii_upper(char c) noexcept {
    return c >= 'A' && c <= 'Z';
}

char to_ascii_lower(char c) noexcept {
    return is_ascii_upper(c) ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool decode_utf8_domain(std::string_view s, std::vector<uint32_t>& out_cps) {
    out_cps.clear();
    size_t i = 0U;
    while (i < s.size()) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        uint32_t cp = 0U;
        if (b0 < kAsciiLimit) {
            cp = static_cast<uint32_t>(to_ascii_lower(static_cast<char>(b0)));
            ++i;
        } else if ((b0 & 0xE0U) == 0xC0U && i + 1U < s.size()) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1U]);
            if ((b1 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
            i += 2U;
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < s.size()) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1U]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            i += 3U;
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < s.size()) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1U]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2U]);
            const uint8_t b3 = static_cast<uint8_t>(s[i + 3U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            i += 4U;
        } else {
            return false;
        }
        if (cp > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) return false;
        out_cps.push_back(cp);
    }
    return true;
}

void encode_utf8_cp(uint32_t cp, std::string& out) {
    if (cp < kAsciiLimit) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800U) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp < 0x10000U) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

uint32_t adapt_bias(uint32_t delta, uint32_t numpoints, bool first_time) noexcept {
    delta = first_time ? (delta / GRAVITY_PUNYCODE_DAMP) : (delta / 2U);
    delta += delta / numpoints;
    uint32_t k = 0U;
    const uint32_t limit =
        ((GRAVITY_PUNYCODE_BASE - GRAVITY_PUNYCODE_TMIN) * GRAVITY_PUNYCODE_TMAX) / 2U;
    while (delta > limit) {
        delta /= (GRAVITY_PUNYCODE_BASE - GRAVITY_PUNYCODE_TMIN);
        k += GRAVITY_PUNYCODE_BASE;
    }
    return k + (((GRAVITY_PUNYCODE_BASE - GRAVITY_PUNYCODE_TMIN + 1U) * delta) /
                (delta + GRAVITY_PUNYCODE_SKEW));
}

char encode_punycode_digit(uint32_t d) noexcept {
    return d < kPunycodeDigitAlphaBase ? static_cast<char>('a' + d)
                                      : static_cast<char>('0' + (d - kPunycodeDigitAlphaBase));
}

int decode_punycode_digit(char c) noexcept {
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= '0' && c <= '9') return static_cast<int>(kPunycodeDigitAlphaBase) + (c - '0');
    return -1;
}

bool punycode_encode_label(std::string_view utf8_label, std::string& out_label) {
    out_label.clear();
    bool has_non_ascii = false;
    for (unsigned char ch : utf8_label) {
        if (ch >= kAsciiLimit) {
            has_non_ascii = true;
            break;
        }
    }
    if (!has_non_ascii) {
        out_label.reserve(utf8_label.size());
        for (char ch : utf8_label) out_label.push_back(to_ascii_lower(ch));
        return out_label.size() <= GRAVITY_PUNYCODE_MAX_DOMAIN_LABEL;
    }

    std::vector<uint32_t> cps;
    if (!decode_utf8_domain(utf8_label, cps)) return false;

    out_label = "xn--";
    uint32_t basic_count = 0U;
    for (const uint32_t cp : cps) {
        if (cp < kAsciiLimit) {
            out_label.push_back(static_cast<char>(cp));
            ++basic_count;
        }
    }
    if (basic_count > 0U) out_label.push_back('-');

    uint32_t h = basic_count;
    uint32_t n = GRAVITY_PUNYCODE_INITIAL_N;
    uint32_t delta = 0U;
    uint32_t bias = GRAVITY_PUNYCODE_INITIAL_BIAS;

    while (h < cps.size()) {
        uint32_t m = UINT32_MAX;
        for (const uint32_t cp : cps) {
            if (cp >= n && cp < m) m = cp;
        }
        const uint32_t step = h + 1U;
        if (m - n > (UINT32_MAX - delta) / step) return false;
        delta += (m - n) * step;
        n = m;

        for (const uint32_t cp : cps) {
            if (cp < n) {
                if (delta == UINT32_MAX) return false;
                ++delta;
            } else if (cp == n) {
                uint32_t q = delta;
                for (uint32_t k = GRAVITY_PUNYCODE_BASE;; k += GRAVITY_PUNYCODE_BASE) {
                    const uint32_t t =
                        k <= bias ? GRAVITY_PUNYCODE_TMIN
                                  : (k >= bias + GRAVITY_PUNYCODE_TMAX ? GRAVITY_PUNYCODE_TMAX
                                                                       : (k - bias));
                    if (q < t) break;
                    const uint32_t rem = q - t;
                    const uint32_t base_minus_t = GRAVITY_PUNYCODE_BASE - t;
                    out_label.push_back(encode_punycode_digit(t + (rem % base_minus_t)));
                    q = rem / base_minus_t;
                }
                out_label.push_back(encode_punycode_digit(q));
                bias = adapt_bias(delta, h + 1U, h == basic_count);
                delta = 0U;
                ++h;
            }
        }
        ++delta;
        ++n;
    }
    return out_label.size() <= GRAVITY_PUNYCODE_MAX_DOMAIN_LABEL;
}

bool punycode_decode_label(std::string_view label, std::string& out_utf8) {
    out_utf8.clear();
    if (!(label.size() >= 4U && to_ascii_lower(label[0]) == 'x' &&
          to_ascii_lower(label[1]) == 'n' && label[2] == '-' && label[3] == '-')) {
        for (char c : label) out_utf8.push_back(to_ascii_lower(c));
        return true;
    }

    const std::string_view body = label.substr(4U);
    std::vector<uint32_t> output;
    size_t idx = 0U;
    const size_t delim = body.rfind('-');
    if (delim != std::string_view::npos) {
        for (size_t j = 0U; j < delim; ++j) {
            const uint8_t b = static_cast<uint8_t>(body[j]);
            if (b >= kAsciiLimit) return false;
            output.push_back(b);
        }
        idx = delim + 1U;
    }

    uint32_t n = GRAVITY_PUNYCODE_INITIAL_N;
    uint32_t i = 0U;
    uint32_t bias = GRAVITY_PUNYCODE_INITIAL_BIAS;

    while (idx < body.size()) {
        const uint32_t oldi = i;
        uint32_t w = 1U;
        for (uint32_t k = GRAVITY_PUNYCODE_BASE;; k += GRAVITY_PUNYCODE_BASE) {
            if (idx >= body.size()) return false;
            const int d = decode_punycode_digit(body[idx++]);
            if (d < 0) return false;
            const uint32_t digit = static_cast<uint32_t>(d);
            if (digit > (UINT32_MAX - i) / w) return false;
            i += digit * w;
            const uint32_t t =
                k <= bias ? GRAVITY_PUNYCODE_TMIN
                          : (k >= bias + GRAVITY_PUNYCODE_TMAX ? GRAVITY_PUNYCODE_TMAX : (k - bias));
            if (digit < t) break;
            const uint32_t base_minus_t = GRAVITY_PUNYCODE_BASE - t;
            if (w > UINT32_MAX / base_minus_t) return false;
            w *= base_minus_t;
        }
        const uint32_t out_len_plus1 = static_cast<uint32_t>(output.size()) + 1U;
        bias = adapt_bias(i - oldi, out_len_plus1, oldi == 0U);
        if (i / out_len_plus1 > UINT32_MAX - n) return false;
        n += i / out_len_plus1;
        i %= out_len_plus1;
        output.insert(output.begin() + static_cast<ptrdiff_t>(i), n);
        ++i;
    }

    for (const uint32_t cp : output) encode_utf8_cp(cp, out_utf8);
    return true;
}

int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string form_decode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0U; i < s.size(); ++i) {
        if (s[i] == '+') {
            out.push_back(' ');
        } else if (s[i] == '%' && i + 2U < s.size()) {
            const int h1 = hex_digit(s[i + 1U]);
            const int h2 = hex_digit(s[i + 2U]);
            if (h1 >= 0 && h2 >= 0) {
                out.push_back(static_cast<char>((h1 << 4) | h2));
                i += 2U;
                continue;
            }
            out.push_back(s[i]);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string form_encode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == ' ') {
            out.push_back('+');
        } else if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                   (c >= 'a' && c <= 'z') || c == '*' || c == '-' || c == '.' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHexDigits[(c >> 4U) & 0x0FU]);
            out.push_back(kHexDigits[c & 0x0FU]);
        }
    }
    return out;
}

GravityStatus make_owned_buf(const GravityAllocator* allocator,
                             std::string_view text,
                             GravityOwnedBuffer* out_buf) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    auto* mem = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, text.size() + 1U, alignof(uint8_t)));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    if (!text.empty()) std::memcpy(mem, text.data(), text.size());
    mem[text.size()] = '\0';
    out_buf->allocator = alloc;
    out_buf->data = mem;
    out_buf->length = text.size();
    out_buf->capacity = text.size() + 1U;
    return GRAVITY_OK;
}

} /* namespace */

static bool is_uts46_disallowed_cp(uint32_t cp) noexcept {
    if (cp == 0xFFFDUL) return true;
    if ((cp >= 0xFDD0UL && cp <= 0xFDEFUL) || (cp & 0xFFFFUL) >= 0xFFFEUL) return true;
    if (cp == 0x00A0UL || cp == 0x1680UL || (cp >= 0x2000UL && cp <= 0x200AUL) ||
        cp == 0x2028UL || cp == 0x2029UL || cp == 0x202FUL || cp == 0x205FUL || cp == 0x3000UL) {
        return true;
    }
    return false;
}

static bool is_uts46_forbidden_mapped_ascii(uint32_t cp) noexcept {
    if (cp <= 0x20UL || cp == 0x7FUL) return true;
    switch (cp) {
        case '%': case '#': case '/': case ':': case '<': case '>':
        case '?': case '@': case '[': case '\\': case ']': case '^': case '|':
            return true;
        default:
            return false;
    }
}

static bool normalize_uts46_domain(std::string_view input, std::string& out_mapped) {
    out_mapped.clear();
    out_mapped.reserve(input.size());
    size_t i = 0U;
    while (i < input.size()) {
        const uint8_t b0 = static_cast<uint8_t>(input[i]);
        uint32_t cp = 0U;
        if (b0 < kAsciiLimit) {
            cp = b0;
            ++i;
        } else if ((b0 & 0xE0U) == 0xC0U && i + 1U < input.size()) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1U]);
            if ((b1 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
            if (cp < 0x80UL) return false;
            i += 2U;
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < input.size()) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1U]);
            const uint8_t b2 = static_cast<uint8_t>(input[i + 2U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            if (cp < 0x800UL || (cp >= 0xD800UL && cp <= 0xDFFFUL)) return false;
            i += 3U;
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < input.size()) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1U]);
            const uint8_t b2 = static_cast<uint8_t>(input[i + 2U]);
            const uint8_t b3 = static_cast<uint8_t>(input[i + 3U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            if (cp < 0x10000UL) return false;
            i += 4U;
        } else {
            return false;
        }
        if (cp > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT) || is_uts46_disallowed_cp(cp)) {
            return false;
        }
        /* UTS #46 default-ignorable / mapped-to-empty */
        if (cp == 0x00ADUL || cp == 0x200BUL || cp == 0x2060UL || cp == 0xFEFFUL) {
            continue;
        }
        /* Ideographic label separators -> ASCII '.' */
        if (cp == 0x3002UL || cp == 0xFF0EUL || cp == 0xFF61UL) {
            out_mapped.push_back('.');
            continue;
        }
        /* Fullwidth ASCII U+FF01..U+FF5E */
        if (cp >= 0xFF01UL && cp <= 0xFF5EUL) {
            cp = (cp - 0xFF01UL) + 0x21UL;
        }
        if (cp < kAsciiLimit) {
            if (is_uts46_forbidden_mapped_ascii(cp)) return false;
            out_mapped.push_back(to_ascii_lower(static_cast<char>(cp)));
        } else {
            encode_utf8_cp(cp, out_mapped);
        }
    }
    return !out_mapped.empty();
}

bool domain_to_ascii_string(std::string_view utf8_domain, std::string& out_ascii) {
    out_ascii.clear();
    if (utf8_domain.empty()) return false;
    std::string mapped;
    if (!normalize_uts46_domain(utf8_domain, mapped)) return false;
    size_t pos = 0U;
    std::string label_enc;
    while (pos <= mapped.size()) {
        const size_t dot = mapped.find('.', pos);
        const std::string_view raw_lbl =
            dot == std::string_view::npos ? std::string_view(mapped).substr(pos)
                                          : std::string_view(mapped).substr(pos, dot - pos);
        if (!punycode_encode_label(raw_lbl, label_enc)) return false;
        if (!out_ascii.empty()) out_ascii.push_back('.');
        out_ascii.append(label_enc);
        if (dot == std::string_view::npos) break;
        pos = dot + 1U;
        if (pos == mapped.size()) {
            out_ascii.push_back('.');
            break;
        }
    }
    return out_ascii.size() <= GRAVITY_PUNYCODE_MAX_DOMAIN_LEN;
}

bool domain_to_unicode_string(std::string_view ascii_domain, std::string& out_utf8) {
    out_utf8.clear();
    if (ascii_domain.empty()) return false;
    size_t pos = 0U;
    std::string label_dec;
    while (pos <= ascii_domain.size()) {
        const size_t dot = ascii_domain.find('.', pos);
        const std::string_view raw_lbl =
            dot == std::string_view::npos ? ascii_domain.substr(pos) : ascii_domain.substr(pos, dot - pos);
        if (!punycode_decode_label(raw_lbl, label_dec)) return false;
        if (!out_utf8.empty()) out_utf8.push_back('.');
        out_utf8.append(label_dec);
        if (dot == std::string_view::npos) break;
        pos = dot + 1U;
        if (pos == ascii_domain.size()) {
            out_utf8.push_back('.');
            break;
        }
    }
    return true;
}

bool is_windows_drive_letter_segment(std::string_view seg) noexcept {
    return seg.size() == 2U &&
           ((seg[0] >= 'a' && seg[0] <= 'z') || (seg[0] >= 'A' && seg[0] <= 'Z')) &&
           (seg[1] == ':' || seg[1] == '|');
}

} /* namespace gravity::url_internal */

struct GravityUrlSearchParams {
    const GravityAllocator* allocator = nullptr;
    struct Entry {
        std::string name;
        std::string value;
    };
    std::vector<Entry> entries;
};

extern "C" {

GravityStatus gravity_url_domain_to_ascii(const char* utf8_domain,
                                          size_t len,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_ascii) {
    if (out_ascii == nullptr || (utf8_domain == nullptr && len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    *out_ascii = GravityOwnedBuffer{};
    std::string res;
    if (!gravity::url_internal::domain_to_ascii_string(
            std::string_view(utf8_domain != nullptr ? utf8_domain : "", len), res)) {
        return GRAVITY_ERR_SYNTAX;
    }
    return gravity::url_internal::make_owned_buf(allocator, res, out_ascii);
}

GravityStatus gravity_url_domain_to_unicode(const char* ascii_domain,
                                            size_t len,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_utf8) {
    if (out_utf8 == nullptr || (ascii_domain == nullptr && len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    *out_utf8 = GravityOwnedBuffer{};
    std::string res;
    if (!gravity::url_internal::domain_to_unicode_string(
            std::string_view(ascii_domain != nullptr ? ascii_domain : "", len), res)) {
        return GRAVITY_ERR_SYNTAX;
    }
    return gravity::url_internal::make_owned_buf(allocator, res, out_utf8);
}

GravityUrlSearchParams* gravity_url_search_params_create(const char* query,
                                                         size_t len,
                                                         const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityUrlSearchParams),
                                      alignof(GravityUrlSearchParams));
    if (mem == nullptr) return nullptr;
    auto* params = new (mem) GravityUrlSearchParams();
    params->allocator = alloc;

    std::string_view q(query != nullptr ? query : "", len);
    if (q.starts_with("?")) q.remove_prefix(1U);
    size_t pos = 0U;
    while (pos < q.size()) {
        const size_t amp = q.find('&', pos);
        const std::string_view pair =
            amp == std::string_view::npos ? q.substr(pos) : q.substr(pos, amp - pos);
        pos = (amp == std::string_view::npos) ? q.size() : (amp + 1U);
        if (pair.empty()) continue;
        const size_t eq = pair.find('=');
        if (eq == std::string_view::npos) {
            params->entries.push_back({gravity::url_internal::form_decode(pair), {}});
        } else {
            params->entries.push_back({gravity::url_internal::form_decode(pair.substr(0U, eq)),
                                       gravity::url_internal::form_decode(pair.substr(eq + 1U))});
        }
    }
    return params;
}

void gravity_url_search_params_destroy(GravityUrlSearchParams* params) {
    if (params == nullptr) return;
    const GravityAllocator* alloc = params->allocator;
    params->~GravityUrlSearchParams();
    gravity_free_aligned(alloc, params, sizeof(GravityUrlSearchParams),
                         alignof(GravityUrlSearchParams));
}

size_t gravity_url_search_params_count(const GravityUrlSearchParams* params) {
    return params != nullptr ? params->entries.size() : 0U;
}

GravityStrSpan gravity_url_search_params_name_at(const GravityUrlSearchParams* params, size_t idx) {
    if (params == nullptr || idx >= params->entries.size()) return GravityStrSpan{};
    return GravityStrSpan{params->entries[idx].name.data(), params->entries[idx].name.size()};
}

GravityStrSpan gravity_url_search_params_value_at(const GravityUrlSearchParams* params, size_t idx) {
    if (params == nullptr || idx >= params->entries.size()) return GravityStrSpan{};
    return GravityStrSpan{params->entries[idx].value.data(), params->entries[idx].value.size()};
}

bool gravity_url_search_params_get(const GravityUrlSearchParams* params,
                                   const char* name,
                                   size_t name_len,
                                   GravityStrSpan* out_value) {
    if (params == nullptr || name == nullptr || out_value == nullptr) return false;
    const std::string_view target(name, name_len);
    for (const auto& e : params->entries) {
        if (e.name == target) {
            *out_value = GravityStrSpan{e.value.data(), e.value.size()};
            return true;
        }
    }
    return false;
}

GravityStatus gravity_url_search_params_set(GravityUrlSearchParams* params,
                                            const char* name,
                                            size_t name_len,
                                            const char* value,
                                            size_t value_len) {
    if (params == nullptr || (name == nullptr && name_len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    const std::string n(name != nullptr ? name : "", name_len);
    const std::string v(value != nullptr ? value : "", value_len);
    bool updated = false;
    std::vector<GravityUrlSearchParams::Entry> next;
    next.reserve(params->entries.size() + 1U);
    for (auto& e : params->entries) {
        if (e.name == n) {
            if (!updated) {
                next.push_back({n, v});
                updated = true;
            }
        } else {
            next.push_back(std::move(e));
        }
    }
    if (!updated) next.push_back({n, v});
    params->entries = std::move(next);
    return GRAVITY_OK;
}

GravityStatus gravity_url_search_params_append(GravityUrlSearchParams* params,
                                               const char* name,
                                               size_t name_len,
                                               const char* value,
                                               size_t value_len) {
    if (params == nullptr || (name == nullptr && name_len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    params->entries.push_back({std::string(name != nullptr ? name : "", name_len),
                               std::string(value != nullptr ? value : "", value_len)});
    return GRAVITY_OK;
}

void gravity_url_search_params_delete(GravityUrlSearchParams* params,
                                      const char* name,
                                      size_t name_len) {
    if (params == nullptr || name == nullptr) return;
    const std::string_view target(name, name_len);
    std::erase_if(params->entries,
                  [&](const GravityUrlSearchParams::Entry& e) { return e.name == target; });
}

GravityStatus gravity_url_search_params_to_string(const GravityUrlSearchParams* params,
                                                  const GravityAllocator* allocator,
                                                  GravityOwnedBuffer* out_str) {
    if (params == nullptr || out_str == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_str = GravityOwnedBuffer{};
    std::string out;
    for (size_t i = 0U; i < params->entries.size(); ++i) {
        if (i > 0U) out.push_back('&');
        out.append(gravity::url_internal::form_encode(params->entries[i].name));
        out.push_back('=');
        out.append(gravity::url_internal::form_encode(params->entries[i].value));
    }
    return gravity::url_internal::make_owned_buf(allocator, out, out_str);
}

} /* extern "C" */
