#include "url_internal.hpp"
#include "gravity/core/spec_constants.h"
#include "gravity/url/url.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#ifdef GRAVITY_HAVE_FULL_IDNA_TABLE
#include "generated_idna_uts46.inc"
#endif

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

#ifndef GRAVITY_HAVE_FULL_IDNA_TABLE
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
#endif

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

#ifndef GRAVITY_HAVE_FULL_IDNA_TABLE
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
#endif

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

#ifdef GRAVITY_HAVE_FULL_IDNA_TABLE

static constexpr uint32_t kHangulSBase = 0xAC00U;
static constexpr uint32_t kHangulLBase = 0x1100U;
static constexpr uint32_t kHangulVBase = 0x1161U;
static constexpr uint32_t kHangulTBase = 0x11A7U;
static constexpr uint32_t kHangulLCount = 19U;
static constexpr uint32_t kHangulVCount = 21U;
static constexpr uint32_t kHangulTCount = 28U;
static constexpr uint32_t kHangulNCount = kHangulVCount * kHangulTCount;
static constexpr uint32_t kHangulSCount = kHangulLCount * kHangulNCount;
static constexpr uint8_t kViramaCcc = 9U;
static constexpr uint32_t kCpDot = 0x002EU;
static constexpr uint32_t kCpZwnj = 0x200CU;
static constexpr uint32_t kCpZwj = 0x200DU;
static constexpr size_t kMaxDomainOutputBytes = 4096U;

static bool decode_utf8_exact(std::string_view input,
                              std::vector<uint32_t>& out_cps,
                              bool& out_has_non_ascii) {
    out_cps.clear();
    out_cps.reserve(input.size());
    out_has_non_ascii = false;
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
            if (cp < 0x80U) return false;
            out_has_non_ascii = true;
            i += 2U;
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < input.size()) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1U]);
            const uint8_t b2 = static_cast<uint8_t>(input[i + 2U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            if (cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU)) return false;
            out_has_non_ascii = true;
            i += 3U;
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < input.size()) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1U]);
            const uint8_t b2 = static_cast<uint8_t>(input[i + 2U]);
            const uint8_t b3 = static_cast<uint8_t>(input[i + 3U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) return false;
            cp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            if (cp < 0x10000U) return false;
            out_has_non_ascii = true;
            i += 4U;
        } else {
            return false;
        }
        if (cp > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) return false;
        out_cps.push_back(cp);
    }
    return true;
}

static void nfd_append_cp(uint32_t cp, std::vector<uint32_t>& out, size_t depth) {
    if (cp >= kHangulSBase && cp < kHangulSBase + kHangulSCount) {
        const uint32_t s_index = cp - kHangulSBase;
        const uint32_t l = kHangulLBase + s_index / kHangulNCount;
        const uint32_t v = kHangulVBase + (s_index % kHangulNCount) / kHangulTCount;
        const uint32_t t = s_index % kHangulTCount;
        out.push_back(l);
        out.push_back(v);
        if (t > 0U) {
            out.push_back(kHangulTBase + t);
        }
        return;
    }
    const Uts46Meta& m = uts46_lookup(cp);
    if (m.decomp_len > 0U && depth < 8U) {
        for (size_t k = 0U; k < m.decomp_len; ++k) {
            nfd_append_cp(kUts46CpPool[m.decomp_off + k], out, depth + 1U);
        }
        return;
    }
    out.push_back(cp);
}

static void normalize_nfc_cps(const std::vector<uint32_t>& src, std::vector<uint32_t>& out) {
    out.clear();
    out.reserve(src.size());
    for (const uint32_t cp : src) {
        nfd_append_cp(cp, out, 0U);
    }
    /* Canonical ordering (insertion sort on ccc > 0) */
    for (size_t i = 1U; i < out.size(); ++i) {
        const uint8_t cur_ccc = uts46_lookup(out[i]).ccc;
        if (cur_ccc == 0U) continue;
        size_t j = i;
        const uint32_t val = out[i];
        while (j > 0U && uts46_lookup(out[j - 1U]).ccc > cur_ccc) {
            out[j] = out[j - 1U];
            --j;
        }
        out[j] = val;
    }
    if (out.empty()) return;

    /* Canonical composition (UAX #15) */
    size_t write_idx = 1U;
    size_t starter_idx = 0U;
    uint8_t last_ccc = uts46_lookup(out[0]).ccc;

    for (size_t i = 1U; i < out.size(); ++i) {
        const uint32_t ch = out[i];
        const uint8_t ch_ccc = uts46_lookup(ch).ccc;
        bool composed = false;

        if (last_ccc < ch_ccc || last_ccc == 0U) {
            const uint32_t st = out[starter_idx];
            /* Algorithmic Hangul L+V and LV+T composition */
            if (st >= kHangulLBase && st < kHangulLBase + kHangulLCount &&
                ch >= kHangulVBase && ch < kHangulVBase + kHangulVCount) {
                const uint32_t lv = kHangulSBase +
                                    ((st - kHangulLBase) * kHangulNCount) +
                                    ((ch - kHangulVBase) * kHangulTCount);
                out[starter_idx] = lv;
                composed = true;
            } else if (st >= kHangulSBase && st < kHangulSBase + kHangulSCount &&
                       ((st - kHangulSBase) % kHangulTCount) == 0U &&
                       ch > kHangulTBase && ch < kHangulTBase + kHangulTCount) {
                out[starter_idx] = st + (ch - kHangulTBase);
                composed = true;
            } else {
                const uint64_t key = (static_cast<uint64_t>(st) << 21U) | ch;
                constexpr size_t kPairCount =
                    sizeof(kUts46NfcCompPairs) / sizeof(kUts46NfcCompPairs[0]);
                auto it = std::lower_bound(
                    kUts46NfcCompPairs, kUts46NfcCompPairs + kPairCount, key,
                    [](const Uts46CompPair& p, uint64_t k) noexcept { return p.key < k; });
                if (it != kUts46NfcCompPairs + kPairCount && it->key == key) {
                    out[starter_idx] = it->composed;
                    composed = true;
                }
            }
        }
        if (composed) {
            continue;
        }
        if (ch_ccc == 0U) {
            starter_idx = write_idx;
            last_ccc = 0U;
        } else {
            last_ccc = ch_ccc;
        }
        out[write_idx++] = ch;
    }
    out.resize(write_idx);
}

static bool punycode_decode_cps(std::string_view label, std::vector<uint32_t>& out_cps) {
    out_cps.clear();
    if (label.size() < 4U) return false;
    const std::string_view body = label.substr(4U);
    size_t idx = 0U;
    const size_t delim = body.rfind('-');
    if (delim != std::string_view::npos) {
        if (delim == 0U) {
            /* Leading '-' in punycode body without any basic chars */
            return false;
        }
        for (size_t j = 0U; j < delim; ++j) {
            const uint8_t b = static_cast<uint8_t>(body[j]);
            if (b >= kAsciiLimit) return false;
            out_cps.push_back(b);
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
        const uint32_t out_len_plus1 = static_cast<uint32_t>(out_cps.size()) + 1U;
        bias = adapt_bias(i - oldi, out_len_plus1, oldi == 0U);
        if (i / out_len_plus1 > UINT32_MAX - n) return false;
        n += i / out_len_plus1;
        i %= out_len_plus1;
        if (n > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) return false;
        out_cps.insert(out_cps.begin() + static_cast<ptrdiff_t>(i), n);
        ++i;
    }
    return !out_cps.empty();
}

static bool punycode_encode_cps_unbounded(const std::vector<uint32_t>& cps, std::string& out_label) {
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
                                  : (k >= bias + GRAVITY_PUNYCODE_TMAX ? GRAVITY_PUNYCODE_TMAX : (k - bias));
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
    return true;
}

static bool check_joiners_rfc5892(const std::vector<uint32_t>& label) noexcept {
    for (size_t i = 0U; i < label.size(); ++i) {
        if (label[i] == kCpZwj) {
            if (i == 0U || uts46_lookup(label[i - 1U]).ccc != kViramaCcc) {
                return false;
            }
        } else if (label[i] == kCpZwnj) {
            if (i > 0U && uts46_lookup(label[i - 1U]).ccc == kViramaCcc) {
                continue;
            }
            size_t left = i;
            while (left > 0U && uts46_lookup(label[left - 1U]).join_type == kJoinT) {
                --left;
            }
            if (left == 0U) return false;
            const uint8_t lj = uts46_lookup(label[left - 1U]).join_type;
            if (lj != kJoinL && lj != kJoinD) return false;

            size_t right = i + 1U;
            while (right < label.size() && uts46_lookup(label[right]).join_type == kJoinT) {
                ++right;
            }
            if (right >= label.size()) return false;
            const uint8_t rj = uts46_lookup(label[right]).join_type;
            if (rj != kJoinR && rj != kJoinD) return false;
        }
    }
    return true;
}

static bool check_bidi_rfc5893_label(const std::vector<uint32_t>& label) noexcept {
    if (label.empty()) return true;
    const uint8_t b0 = uts46_lookup(label[0]).bidi;
    if (b0 != kBidiL && b0 != kBidiRAl) return false;

    const bool is_rtl = (b0 == kBidiRAl);
    bool seen_en = false;
    bool seen_an = false;
    uint8_t last_non_nsm = kBidiOther;

    for (const uint32_t cp : label) {
        const uint8_t bc = uts46_lookup(cp).bidi;
        if (is_rtl) {
            if (bc != kBidiRAl && bc != kBidiAn && bc != kBidiEn &&
                bc != kBidiWeakOn && bc != kBidiNsm) {
                return false;
            }
            if (bc == kBidiEn) seen_en = true;
            if (bc == kBidiAn) seen_an = true;
            if (seen_en && seen_an) return false;
        } else {
            if (bc != kBidiL && bc != kBidiEn && bc != kBidiWeakOn && bc != kBidiNsm) {
                return false;
            }
        }
        if (bc != kBidiNsm) {
            last_non_nsm = bc;
        }
    }
    if (is_rtl) {
        return last_non_nsm == kBidiRAl || last_non_nsm == kBidiEn || last_non_nsm == kBidiAn;
    }
    return last_non_nsm == kBidiL || last_non_nsm == kBidiEn;
}

bool domain_to_ascii_string(std::string_view utf8_domain, std::string& out_ascii) {
    out_ascii.clear();
    if (utf8_domain.empty()) return false;

    std::vector<uint32_t> raw_cps;
    bool has_non_ascii = false;
    if (!decode_utf8_exact(utf8_domain, raw_cps, has_non_ascii)) {
        return false;
    }

    if (!has_non_ascii) {
        out_ascii.reserve(raw_cps.size());
        for (const uint32_t cp : raw_cps) {
            if (is_uts46_forbidden_mapped_ascii(cp)) {
                out_ascii.clear();
                return false;
            }
            out_ascii.push_back(to_ascii_lower(static_cast<char>(cp)));
        }
        return out_ascii.size() <= kMaxDomainOutputBytes;
    }

    /* Step 1: Map per UTS #46 (Transitional=false, UseSTD3ASCIIRules=false) */
    std::vector<uint32_t> mapped_cps;
    mapped_cps.reserve(raw_cps.size());
    for (const uint32_t cp : raw_cps) {
        const Uts46Meta& m = uts46_lookup(cp);
        if (m.status == kUts46Disallowed) {
            return false;
        }
        if (m.status == kUts46Ignored) {
            continue;
        }
        if (m.status == kUts46Mapped) {
            for (size_t k = 0U; k < m.map_len; ++k) {
                mapped_cps.push_back(kUts46CpPool[m.map_off + k]);
            }
            continue;
        }
        mapped_cps.push_back(cp);
    }

    /* Step 2: Unicode NFC Normalization */
    std::vector<uint32_t> nfc_cps;
    normalize_nfc_cps(mapped_cps, nfc_cps);

    /* Step 3: Split into labels on '.' */
    std::vector<std::vector<uint32_t>> labels;
    labels.emplace_back();
    for (const uint32_t cp : nfc_cps) {
        if (cp == kCpDot) {
            labels.emplace_back();
        } else {
            labels.back().push_back(cp);
        }
    }

    /* Step 4a: Decode & validate explicit xn-- labels first */
    std::vector<uint32_t> decoded_cps;
    std::vector<uint32_t> check_nfc;
    for (auto& lbl : labels) {
        if (lbl.size() >= 4U && lbl[0] == 'x' && lbl[1] == 'n' && lbl[2] == '-' && lbl[3] == '-') {
            std::string ascii_lbl;
            ascii_lbl.reserve(lbl.size());
            for (const uint32_t cp : lbl) {
                if (cp >= kAsciiLimit) return false;
                ascii_lbl.push_back(static_cast<char>(cp));
            }
            if (!punycode_decode_cps(ascii_lbl, decoded_cps)) return false;
            bool has_non_ascii_dec = false;
            for (const uint32_t dcp : decoded_cps) {
                if (dcp >= kAsciiLimit) has_non_ascii_dec = true;
                const Uts46Meta& dm = uts46_lookup(dcp);
                if (dm.status == kUts46Disallowed || dm.status == kUts46Ignored ||
                    dm.status == kUts46Mapped) {
                    return false;
                }
            }
            if (!has_non_ascii_dec) return false;
            normalize_nfc_cps(decoded_cps, check_nfc);
            if (check_nfc != decoded_cps) return false;
            lbl = decoded_cps;
        }
    }

    /* Check domain-wide Bidi trigger (RFC 5893 §2) */
    bool domain_is_bidi = false;
    for (const auto& lbl : labels) {
        for (const uint32_t cp : lbl) {
            const uint8_t bc = uts46_lookup(cp).bidi;
            if (bc == kBidiRAl || bc == kBidiAn) {
                domain_is_bidi = true;
                break;
            }
        }
        if (domain_is_bidi) break;
    }

    /* Step 4b: Validate & Punycode-encode each label */
    std::string enc_lbl;
    for (size_t li = 0U; li < labels.size(); ++li) {
        const auto& lbl = labels[li];
        if (li > 0U) out_ascii.push_back('.');
        if (lbl.empty()) continue;

        if (uts46_lookup(lbl[0]).is_mark != 0U) return false;
        if (!check_joiners_rfc5892(lbl)) return false;
        if (domain_is_bidi && !check_bidi_rfc5893_label(lbl)) return false;

        bool lbl_non_ascii = false;
        for (const uint32_t cp : lbl) {
            if (cp >= kAsciiLimit) {
                lbl_non_ascii = true;
                break;
            }
        }
        if (lbl_non_ascii) {
            if (!punycode_encode_cps_unbounded(lbl, enc_lbl)) return false;
            out_ascii.append(enc_lbl);
        } else {
            for (const uint32_t cp : lbl) {
                if (is_uts46_forbidden_mapped_ascii(cp)) return false;
                out_ascii.push_back(static_cast<char>(cp));
            }
        }
    }

    if (out_ascii.empty() || out_ascii.size() > kMaxDomainOutputBytes) return false;
    for (unsigned char b : out_ascii) {
        if (is_uts46_forbidden_mapped_ascii(b)) return false;
    }
    return true;
}

#else

static bool is_uts46_disallowed_cp(uint32_t cp) noexcept {
    if (cp == 0xFFFDUL) return true;
    if ((cp >= 0xFDD0UL && cp <= 0xFDEFUL) || (cp & 0xFFFFUL) >= 0xFFFEUL) return true;
    if (cp == 0x00A0UL || cp == 0x1680UL || (cp >= 0x2000UL && cp <= 0x200AUL) ||
        cp == 0x2028UL || cp == 0x2029UL || cp == 0x202FUL || cp == 0x205FUL || cp == 0x3000UL) {
        return true;
    }
    return false;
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
        if (cp == 0x00ADUL || cp == 0x200BUL || cp == 0x2060UL || cp == 0xFEFFUL) {
            continue;
        }
        if (cp == 0x3002UL || cp == 0xFF0EUL || cp == 0xFF61UL) {
            out_mapped.push_back('.');
            continue;
        }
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

#endif /* GRAVITY_HAVE_FULL_IDNA_TABLE */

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
    GravityUrl* owner_url = nullptr;
    struct Entry {
        std::string name;
        std::string value;
    };
    std::vector<Entry> entries;
};

namespace gravity::url_internal {

static std::string sanitize_utf8_lossy(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    size_t i = 0U;
    while (i < raw.size()) {
        const uint8_t b0 = static_cast<uint8_t>(raw[i]);
        uint32_t cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
        if (b0 < 0x80U) {
            cp = b0;
            ++i;
        } else if (b0 >= 0xC2U && b0 <= 0xDFU && i + 1U < raw.size()) {
            const uint8_t b1 = static_cast<uint8_t>(raw[i + 1U]);
            if (b1 >= 0x80U && b1 <= 0xBFU) {
                cp = ((static_cast<uint32_t>(b0 & 0x1FU)) << 6U) | static_cast<uint32_t>(b1 & 0x3FU);
                i += 2U;
            } else {
                ++i;
            }
        } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
            const uint8_t lo = (b0 == 0xE0U) ? 0xA0U : 0x80U;
            if (i + 2U < raw.size() && static_cast<uint8_t>(raw[i + 1U]) >= lo &&
                static_cast<uint8_t>(raw[i + 1U]) <= 0xBFU &&
                static_cast<uint8_t>(raw[i + 2U]) >= 0x80U &&
                static_cast<uint8_t>(raw[i + 2U]) <= 0xBFU) {
                cp = ((static_cast<uint32_t>(b0 & 0x0FU)) << 12U) |
                     ((static_cast<uint32_t>(raw[i + 1U] & 0x3FU)) << 6U) |
                     static_cast<uint32_t>(raw[i + 2U] & 0x3FU);
                if (cp >= 0xD800U && cp <= 0xDFFFU) {
                    cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
                }
                i += 3U;
            } else {
                ++i;
            }
        } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
            const uint8_t lo = (b0 == 0xF0U) ? 0x90U : 0x80U;
            const uint8_t hi = (b0 == 0xF4U) ? 0x8FU : 0xBFU;
            if (i + 3U < raw.size() && static_cast<uint8_t>(raw[i + 1U]) >= lo &&
                static_cast<uint8_t>(raw[i + 1U]) <= hi &&
                static_cast<uint8_t>(raw[i + 2U]) >= 0x80U &&
                static_cast<uint8_t>(raw[i + 2U]) <= 0xBFU &&
                static_cast<uint8_t>(raw[i + 3U]) >= 0x80U &&
                static_cast<uint8_t>(raw[i + 3U]) <= 0xBFU) {
                cp = ((static_cast<uint32_t>(b0 & 0x07U)) << 18U) |
                     ((static_cast<uint32_t>(raw[i + 1U] & 0x3FU)) << 12U) |
                     ((static_cast<uint32_t>(raw[i + 2U] & 0x3FU)) << 6U) |
                     static_cast<uint32_t>(raw[i + 3U] & 0x3FU);
                i += 4U;
            } else {
                ++i;
            }
        } else {
            ++i;
        }
        encode_utf8_cp(cp, out);
    }
    return out;
}

static void parse_params_into(std::string_view q,
                            std::vector<GravityUrlSearchParams::Entry>& dst) {
    dst.clear();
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
            dst.push_back({sanitize_utf8_lossy(form_decode(pair)), {}});
        } else {
            dst.push_back({sanitize_utf8_lossy(form_decode(pair.substr(0U, eq))),
                           sanitize_utf8_lossy(form_decode(pair.substr(eq + 1U)))});
        }
    }
}

static std::string serialize_params(const std::vector<GravityUrlSearchParams::Entry>& entries) {
    std::string out;
    for (size_t i = 0U; i < entries.size(); ++i) {
        if (i > 0U) out.push_back('&');
        out.append(form_encode(entries[i].name));
        out.push_back('=');
        out.append(form_encode(entries[i].value));
    }
    return out;
}

static void notify_owner(GravityUrlSearchParams* params) {
    if (params != nullptr && params->owner_url != nullptr) {
        url_apply_search_params_string(params->owner_url, serialize_params(params->entries));
    }
}

static bool next_utf16_unit(std::string_view s,
                            size_t* pos,
                            uint16_t* pending_low,
                            uint16_t* out_unit) noexcept {
    if (*pending_low != 0U) {
        *out_unit = *pending_low;
        *pending_low = 0U;
        return true;
    }
    if (*pos >= s.size()) {
        return false;
    }
    const uint8_t b0 = static_cast<uint8_t>(s[*pos]);
    uint32_t cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
    if (b0 < 0x80U) {
        cp = b0;
        ++(*pos);
    } else if (b0 >= 0xC2U && b0 <= 0xDFU && *pos + 1U < s.size()) {
        cp = ((static_cast<uint32_t>(b0 & 0x1FU)) << 6U) |
             static_cast<uint32_t>(static_cast<uint8_t>(s[*pos + 1U]) & 0x3FU);
        *pos += 2U;
    } else if (b0 >= 0xE0U && b0 <= 0xEFU && *pos + 2U < s.size()) {
        cp = ((static_cast<uint32_t>(b0 & 0x0FU)) << 12U) |
             ((static_cast<uint32_t>(static_cast<uint8_t>(s[*pos + 1U]) & 0x3FU)) << 6U) |
             static_cast<uint32_t>(static_cast<uint8_t>(s[*pos + 2U]) & 0x3FU);
        *pos += 3U;
    } else if (b0 >= 0xF0U && b0 <= 0xF4U && *pos + 3U < s.size()) {
        cp = ((static_cast<uint32_t>(b0 & 0x07U)) << 18U) |
             ((static_cast<uint32_t>(static_cast<uint8_t>(s[*pos + 1U]) & 0x3FU)) << 12U) |
             ((static_cast<uint32_t>(static_cast<uint8_t>(s[*pos + 2U]) & 0x3FU)) << 6U) |
             static_cast<uint32_t>(static_cast<uint8_t>(s[*pos + 3U]) & 0x3FU);
        *pos += 4U;
    } else {
        ++(*pos);
    }
    if (cp >= 0x10000U) {
        const uint32_t adj = cp - 0x10000U;
        *out_unit = static_cast<uint16_t>(0xD800U + (adj >> 10U));
        *pending_low = static_cast<uint16_t>(0xDC00U + (adj & 0x3FFU));
    } else {
        *out_unit = static_cast<uint16_t>(cp);
    }
    return true;
}

static bool compare_utf8_as_utf16_lt(std::string_view a, std::string_view b) noexcept {
    size_t pa = 0U;
    size_t pb = 0U;
    uint16_t loa = 0U;
    uint16_t lob = 0U;
    for (;;) {
        uint16_t ua = 0U;
        uint16_t ub = 0U;
        const bool ha = next_utf16_unit(a, &pa, &loa, &ua);
        const bool hb = next_utf16_unit(b, &pb, &lob, &ub);
        if (!ha || !hb) {
            return !ha && hb;
        }
        if (ua != ub) {
            return ua < ub;
        }
    }
}

void url_params_sync_from_query(GravityUrlSearchParams* params, std::string_view raw_query) {
    if (params == nullptr) return;
    parse_params_into(raw_query, params->entries);
}

GravityUrlSearchParams* url_params_create_linked(GravityUrl* owner, const GravityAllocator* alloc) {
    const GravityAllocator* eff = alloc != nullptr ? alloc : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(eff, sizeof(GravityUrlSearchParams),
                                      alignof(GravityUrlSearchParams));
    if (mem == nullptr) return nullptr;
    auto* params = new (mem) GravityUrlSearchParams();
    params->allocator = eff;
    params->owner_url = owner;
    parse_params_into(url_get_query_string(owner), params->entries);
    return params;
}

void url_params_destroy_owned(GravityUrlSearchParams* params) {
    if (params == nullptr) return;
    const GravityAllocator* alloc = params->allocator;
    params->owner_url = nullptr;
    params->~GravityUrlSearchParams();
    gravity_free_aligned(alloc, params, sizeof(GravityUrlSearchParams),
                         alignof(GravityUrlSearchParams));
}

} /* namespace gravity::url_internal */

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
    gravity::url_internal::parse_params_into(
        std::string_view(query != nullptr ? query : "", len), params->entries);
    return params;
}

void gravity_url_search_params_destroy(GravityUrlSearchParams* params) {
    if (params == nullptr || params->owner_url != nullptr) return;
    gravity::url_internal::url_params_destroy_owned(params);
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
    if (params == nullptr || (name == nullptr && name_len > 0U) || out_value == nullptr) return false;
    const std::string_view target(name != nullptr ? name : "", name_len);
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
    gravity::url_internal::notify_owner(params);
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
    gravity::url_internal::notify_owner(params);
    return GRAVITY_OK;
}

void gravity_url_search_params_delete(GravityUrlSearchParams* params,
                                      const char* name,
                                      size_t name_len) {
    if (params == nullptr || (name == nullptr && name_len > 0U)) return;
    const std::string_view target(name != nullptr ? name : "", name_len);
    std::erase_if(params->entries,
                  [&](const GravityUrlSearchParams::Entry& e) { return e.name == target; });
    gravity::url_internal::notify_owner(params);
}

void gravity_url_search_params_delete_value(GravityUrlSearchParams* params,
                                            const char* name,
                                            size_t name_len,
                                            const char* value,
                                            size_t value_len) {
    if (params == nullptr || (name == nullptr && name_len > 0U)) return;
    const std::string_view tn(name != nullptr ? name : "", name_len);
    const std::string_view tv(value != nullptr ? value : "", value_len);
    std::erase_if(params->entries, [&](const GravityUrlSearchParams::Entry& e) {
        return e.name == tn && e.value == tv;
    });
    gravity::url_internal::notify_owner(params);
}

bool gravity_url_search_params_has(const GravityUrlSearchParams* params,
                                   const char* name,
                                   size_t name_len) {
    if (params == nullptr || (name == nullptr && name_len > 0U)) return false;
    const std::string_view target(name != nullptr ? name : "", name_len);
    for (const auto& e : params->entries) {
        if (e.name == target) return true;
    }
    return false;
}

bool gravity_url_search_params_has_value(const GravityUrlSearchParams* params,
                                         const char* name,
                                         size_t name_len,
                                         const char* value,
                                         size_t value_len) {
    if (params == nullptr || (name == nullptr && name_len > 0U)) return false;
    const std::string_view tn(name != nullptr ? name : "", name_len);
    const std::string_view tv(value != nullptr ? value : "", value_len);
    for (const auto& e : params->entries) {
        if (e.name == tn && e.value == tv) return true;
    }
    return false;
}

GravityStatus gravity_url_search_params_get_all(const GravityUrlSearchParams* params,
                                                const char* name,
                                                size_t name_len,
                                                const GravityAllocator* allocator,
                                                GravityStrSpan** out_values,
                                                size_t* out_count) {
    if (params == nullptr || (name == nullptr && name_len > 0U) ||
        out_values == nullptr || out_count == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_values = nullptr;
    *out_count = 0U;
    const std::string_view target(name != nullptr ? name : "", name_len);
    size_t cnt = 0U;
    for (const auto& e : params->entries) {
        if (e.name == target) ++cnt;
    }
    if (cnt == 0U) return GRAVITY_OK;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    auto* arr = static_cast<GravityStrSpan*>(
        gravity_alloc_aligned(alloc, cnt * sizeof(GravityStrSpan), alignof(GravityStrSpan)));
    if (arr == nullptr) return GRAVITY_ERR_OOM;
    size_t idx = 0U;
    for (const auto& e : params->entries) {
        if (e.name == target) {
            arr[idx++] = GravityStrSpan{e.value.data(), e.value.size()};
        }
    }
    *out_values = arr;
    *out_count = cnt;
    return GRAVITY_OK;
}

void gravity_url_search_params_free_values(const GravityAllocator* allocator,
                                           GravityStrSpan* values,
                                           size_t count) {
    if (values == nullptr || count == 0U) return;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    gravity_free_aligned(alloc, values, count * sizeof(GravityStrSpan), alignof(GravityStrSpan));
}

GravityStatus gravity_url_search_params_sort(GravityUrlSearchParams* params) {
    if (params == nullptr) return GRAVITY_ERR_INVALID_ARG;
    std::stable_sort(params->entries.begin(), params->entries.end(),
                     [](const GravityUrlSearchParams::Entry& a,
                        const GravityUrlSearchParams::Entry& b) {
                         return gravity::url_internal::compare_utf8_as_utf16_lt(a.name, b.name);
                     });
    gravity::url_internal::notify_owner(params);
    return GRAVITY_OK;
}

GravityStatus gravity_url_search_params_to_string(const GravityUrlSearchParams* params,
                                                  const GravityAllocator* allocator,
                                                  GravityOwnedBuffer* out_str) {
    if (params == nullptr || out_str == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_str = GravityOwnedBuffer{};
    const std::string out = gravity::url_internal::serialize_params(params->entries);
    return gravity::url_internal::make_owned_buf(allocator, out, out_str);
}

} /* extern "C" */
