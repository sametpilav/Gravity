#include "gravity/net/net.h"
#include "gravity/core/spec_constants.h"
#include "net_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gravity::net_internal {

namespace {

constexpr char kAsciiLowerDelta = 'a' - 'A';
constexpr uint8_t kBase64Invalid = 0xFFU;
constexpr size_t kSha256BlockBytes = 64U;
constexpr size_t kSha256Rounds = 64U;
constexpr size_t kSha512BlockBytes = 128U;
constexpr size_t kSha512Rounds = 80U;
constexpr int64_t kDaysOffsetEpoch = 719468LL;
constexpr int64_t kSecondsPerMinute = 60LL;
constexpr int64_t kSecondsPerHour = 3600LL;
constexpr int64_t kSecondsPerDay = 86400LL;
constexpr size_t kBase64QuantumChars = 4U;
constexpr size_t kBase64MaxPadChars = 2U;
constexpr uint32_t kBase64BitsPerChar = 6U;
constexpr uint32_t kBitsPerByte = 8U;
constexpr uint32_t kBase64PadBitsStep = 2U;
constexpr size_t kCspNoncePrefixLen = 7U; /* "'nonce-" */
constexpr size_t kCspNonceOverheadLen = 8U; /* "'nonce-" + "'" */
constexpr size_t kCspHashMinLen = 10U; /* "'sha256-" (8) + >=1 char + "'" */
constexpr size_t kMaxCspPoliciesPerHeader = 32U;

bool timing_safe_equal(const uint8_t* a, const uint8_t* b, size_t len) noexcept {
    if (a == nullptr || b == nullptr) return len == 0U;
    uint8_t diff = 0U;
    for (size_t i = 0U; i < len; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0U;
}

bool parse_saturating_u64_digits(std::string_view sv, int64_t cap, int64_t& out) noexcept {
    if (sv.empty()) return false;
    const uint64_t ucap = (cap > 0) ? static_cast<uint64_t>(cap) : 0ULL;
    uint64_t acc = 0ULL;
    for (char c : sv) {
        if (c < '0' || c > '9') return false;
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (acc < ucap) {
            if (acc > (ucap - d) / static_cast<uint64_t>(GRAVITY_RADIX_DECIMAL)) {
                acc = ucap;
            } else {
                acc = acc * static_cast<uint64_t>(GRAVITY_RADIX_DECIMAL) + d;
            }
        }
    }
    out = static_cast<int64_t>(acc);
    return true;
}

bool collect_combined_header_ci(const std::vector<StoredHeader>& headers,
                                std::string_view name_lower,
                                std::string* out_val) {
    bool found = false;
    std::string combined;
    for (const StoredHeader& h : headers) {
        if (ascii_lower(h.name) == name_lower) {
            if (found) combined.append(", ");
            combined.append(trim_ws(h.value));
            found = true;
        }
    }
    if (found && out_val != nullptr) *out_val = std::move(combined);
    return found;
}

uint16_t default_port_for_scheme_lower(std::string_view scheme_lower) noexcept {
    if (scheme_lower == "http" || scheme_lower == "ws") return GRAVITY_URL_HTTP_PORT;
    if (scheme_lower == "https" || scheme_lower == "wss") return GRAVITY_URL_HTTPS_PORT;
    if (scheme_lower == "ftp") return GRAVITY_URL_FTP_PORT;
    return GRAVITY_URL_DEFAULT_PORT_NONE;
}

std::string serialize_origin_exact(const GravityOrigin& orig) {
    if (orig.is_opaque) return "null";
    const std::string sch = ascii_lower(
        std::string_view(orig.scheme.data != nullptr ? orig.scheme.data : "", orig.scheme.length));
    const std::string host = ascii_lower(
        std::string_view(orig.host.data != nullptr ? orig.host.data : "", orig.host.length));
    std::string out = sch + "://" + host;
    const uint16_t def_p = default_port_for_scheme_lower(sch);
    if (orig.port != GRAVITY_URL_DEFAULT_PORT_NONE && orig.port != def_p) {
        out.push_back(':');
        out.append(std::to_string(orig.port));
    }
    return out;
}

constexpr std::array<uint32_t, kSha256Rounds> kSha256K = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U, 0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U, 0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU, 0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U, 0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U, 0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U, 0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U, 0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U, 0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U,
};

constexpr std::array<uint64_t, kSha512Rounds> kSha512K = {
    0x428A2F98D728AE22ULL, 0x7137449123EF65CDULL, 0xB5C0FBCFEC4D3B2FULL, 0xE9B5DBA58189DBBCULL,
    0x3956C25BF348B538ULL, 0x59F111F1B605D019ULL, 0x923F82A4AF194F9BULL, 0xAB1C5ED5DA6D8118ULL,
    0xD807AA98A3030242ULL, 0x12835B0145706FBEULL, 0x243185BE4EE4B28CULL, 0x550C7DC3D5FFB4E2ULL,
    0x72BE5D74F27B896FULL, 0x80DEB1FE3B1696B1ULL, 0x9BDC06A725C71235ULL, 0xC19BF174CF692694ULL,
    0xE49B69C19EF14AD2ULL, 0xEFBE4786384F25E3ULL, 0x0FC19DC68B8CD5B5ULL, 0x240CA1CC77AC9C65ULL,
    0x2DE92C6F592B0275ULL, 0x4A7484AA6EA6E483ULL, 0x5CB0A9DCBD41FBD4ULL, 0x76F988DA831153B5ULL,
    0x983E5152EE66DFABULL, 0xA831C66D2DB43210ULL, 0xB00327C898FB213FULL, 0xBF597FC7BEEF0EE4ULL,
    0xC6E00BF33DA88FC2ULL, 0xD5A79147930AA725ULL, 0x06CA6351E003826FULL, 0x142929670A0E6E70ULL,
    0x27B70A8546D22FFCULL, 0x2E1B21385C26C926ULL, 0x4D2C6DFC5AC42AEDULL, 0x53380D139D95B3DFULL,
    0x650A73548BAF63DEULL, 0x766A0ABB3C77B2A8ULL, 0x81C2C92E47EDAEE6ULL, 0x92722C851482353BULL,
    0xA2BFE8A14CF10364ULL, 0xA81A664BBC423001ULL, 0xC24B8B70D0F89791ULL, 0xC76C51A30654BE30ULL,
    0xD192E819D6EF5218ULL, 0xD69906245565A910ULL, 0xF40E35855771202AULL, 0x106AA07032BBD1B8ULL,
    0x19A4C116B8D2D0C8ULL, 0x1E376C085141AB53ULL, 0x2748774CDF8EEB99ULL, 0x34B0BCB5E19B48A8ULL,
    0x391C0CB3C5C95A63ULL, 0x4ED8AA4AE3418ACBULL, 0x5B9CCA4F7763E373ULL, 0x682E6FF3D6B2B8A3ULL,
    0x748F82EE5DEFB2FCULL, 0x78A5636F43172F60ULL, 0x84C87814A1F0AB72ULL, 0x8CC702081A6439ECULL,
    0x90BEFFFA23631E28ULL, 0xA4506CEBDE82BDE9ULL, 0xBEF9A3F7B2C67915ULL, 0xC67178F2E372532BULL,
    0xCA273ECEEA26619CULL, 0xD186B8C721C0C207ULL, 0xEADA7DD6CDE0EB1EULL, 0xF57D4F7FEE6ED178ULL,
    0x06F067AA72176FBAULL, 0x0A637DC5A2C898A6ULL, 0x113F9804BEF90DAEULL, 0x1B710B35131C471BULL,
    0x28DB77F523047D84ULL, 0x32CAAB7B40C72493ULL, 0x3C9EBE0A15C9BEBCULL, 0x431D67C49C100D4CULL,
    0x4CC5D4BECB3E42B6ULL, 0x597F299CFC657E2AULL, 0x5FCB6FAB3AD6FAECULL, 0x6C44198C4A475817ULL,
};

constexpr std::array<uint32_t, 8> kSha256Init = {
    0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
    0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U,
};

constexpr std::array<uint64_t, 8> kSha384Init = {
    0xCBBB9D5DC1059ED8ULL, 0x629A292A367CD507ULL, 0x9159015A3070DD17ULL, 0x152FECD8F70E5939ULL,
    0x67332667FFC00B31ULL, 0x8EB44A8768581511ULL, 0xDB0C2E0D64F98FA7ULL, 0x47B5481DBEFA4FA4ULL,
};

constexpr std::array<uint64_t, 8> kSha512Init = {
    0x6A09E667F3BCC908ULL, 0xBB67AE8584CAA73BULL, 0x3C6EF372FE94F82BULL, 0xA54FF53A5F1D36F1ULL,
    0x510E527FADE682D1ULL, 0x9B05688C2B3E6C1FULL, 0x1F83D9ABFB41BD6BULL, 0x5BE0CD19137E2179ULL,
};

/* Sorted ASCII-lowercase Mozilla Public Suffix List core + country 2LD entries */
constexpr std::array<std::string_view, 73> kPublicSuffixes = {
    "ac", "ac.jp", "ac.uk", "ai", "app", "au", "biz", "biz.tr", "br", "ca",
    "cc", "ch", "cn", "co", "co.in", "co.jp", "co.kr", "co.nz", "co.uk", "co.za",
    "com", "com.au", "com.br", "com.cn", "com.hk", "com.sg", "com.tr", "com.tw", "de", "dev",
    "edu", "edu.tr", "es", "eu", "fi", "fr", "gen.tr", "gg", "gov", "gov.tr",
    "gov.uk", "hk", "in", "info", "int", "io", "it", "jp", "kr", "me",
    "mil", "ne.jp", "net", "net.au", "net.tr", "nl", "no", "nz", "or.jp", "org",
    "org.au", "org.tr", "org.uk", "pl", "ru", "se", "sg", "tr", "tv", "tw",
    "uk", "us", "web.tr",
};

constexpr uint32_t rotr32(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32U - n));
}

constexpr uint64_t rotr64(uint64_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (64U - n));
}

void compute_sha256(const uint8_t* data, size_t len, uint8_t out[GRAVITY_SHA256_DIGEST_SIZE]) noexcept {
    std::array<uint32_t, 8> h = kSha256Init;
    const uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    const size_t rem = len % kSha256BlockBytes;
    const size_t pad_len = (rem < 56U) ? (kSha256BlockBytes - rem) : (2U * kSha256BlockBytes - rem);
    const size_t total = len + pad_len;

    auto byte_at = [&](size_t idx) noexcept -> uint8_t {
        if (idx < len) return data[idx];
        if (idx == len) return 0x80U;
        if (idx >= total - 8U) {
            const size_t shift = (total - 1U - idx) * 8U;
            return static_cast<uint8_t>((bit_len >> shift) & 0xFFULL);
        }
        return 0U;
    };

    for (size_t off = 0U; off < total; off += kSha256BlockBytes) {
        std::array<uint32_t, kSha256Rounds> w{};
        for (size_t i = 0U; i < 16U; ++i) {
            const size_t b = off + i * 4U;
            w[i] = (static_cast<uint32_t>(byte_at(b)) << 24U) |
                   (static_cast<uint32_t>(byte_at(b + 1U)) << 16U) |
                   (static_cast<uint32_t>(byte_at(b + 2U)) << 8U) |
                   static_cast<uint32_t>(byte_at(b + 3U));
        }
        for (size_t i = 16U; i < kSha256Rounds; ++i) {
            const uint32_t s0 = rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
            const uint32_t s1 = rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
            w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hv = h[7];
        for (size_t i = 0U; i < kSha256Rounds; ++i) {
            const uint32_t S1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hv + S1 + ch + kSha256K[i] + w[i];
            const uint32_t S0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;
            hv = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hv;
    }
    for (size_t i = 0U; i < 8U; ++i) {
        out[i * 4U] = static_cast<uint8_t>((h[i] >> 24U) & 0xFFU);
        out[i * 4U + 1U] = static_cast<uint8_t>((h[i] >> 16U) & 0xFFU);
        out[i * 4U + 2U] = static_cast<uint8_t>((h[i] >> 8U) & 0xFFU);
        out[i * 4U + 3U] = static_cast<uint8_t>(h[i] & 0xFFU);
    }
}

void compute_sha512_family(const uint8_t* data,
                           size_t len,
                           const std::array<uint64_t, 8>& init_h,
                           uint8_t* out,
                           size_t out_bytes) noexcept {
    std::array<uint64_t, 8> h = init_h;
    const uint64_t bit_len_lo = static_cast<uint64_t>(len) * 8ULL;
    const uint64_t bit_len_hi = static_cast<uint64_t>(len) >> 61U;
    const size_t rem = len % kSha512BlockBytes;
    const size_t pad_len = (rem < 112U) ? (kSha512BlockBytes - rem) : (2U * kSha512BlockBytes - rem);
    const size_t total = len + pad_len;

    auto byte_at = [&](size_t idx) noexcept -> uint8_t {
        if (idx < len) return data[idx];
        if (idx == len) return 0x80U;
        if (idx >= total - 16U && idx < total - 8U) {
            const size_t shift = (total - 9U - idx) * 8U;
            return static_cast<uint8_t>((bit_len_hi >> shift) & 0xFFULL);
        }
        if (idx >= total - 8U) {
            const size_t shift = (total - 1U - idx) * 8U;
            return static_cast<uint8_t>((bit_len_lo >> shift) & 0xFFULL);
        }
        return 0U;
    };

    for (size_t off = 0U; off < total; off += kSha512BlockBytes) {
        std::array<uint64_t, kSha512Rounds> w{};
        for (size_t i = 0U; i < 16U; ++i) {
            const size_t b = off + i * 8U;
            uint64_t v = 0ULL;
            for (size_t k = 0U; k < 8U; ++k) {
                v = (v << 8U) | static_cast<uint64_t>(byte_at(b + k));
            }
            w[i] = v;
        }
        for (size_t i = 16U; i < kSha512Rounds; ++i) {
            const uint64_t s0 = rotr64(w[i - 15U], 1U) ^ rotr64(w[i - 15U], 8U) ^ (w[i - 15U] >> 7U);
            const uint64_t s1 = rotr64(w[i - 2U], 19U) ^ rotr64(w[i - 2U], 61U) ^ (w[i - 2U] >> 6U);
            w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
        }
        uint64_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hv = h[7];
        for (size_t i = 0U; i < kSha512Rounds; ++i) {
            const uint64_t S1 = rotr64(e, 14U) ^ rotr64(e, 18U) ^ rotr64(e, 41U);
            const uint64_t ch = (e & f) ^ ((~e) & g);
            const uint64_t temp1 = hv + S1 + ch + kSha512K[i] + w[i];
            const uint64_t S0 = rotr64(a, 28U) ^ rotr64(a, 34U) ^ rotr64(a, 39U);
            const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint64_t temp2 = S0 + maj;
            hv = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hv;
    }
    const size_t words = out_bytes / 8U;
    for (size_t i = 0U; i < words; ++i) {
        for (size_t k = 0U; k < 8U; ++k) {
            out[i * 8U + k] = static_cast<uint8_t>((h[i] >> ((7U - k) * 8U)) & 0xFFULL);
        }
    }
}

uint8_t base64_val(unsigned char c) noexcept {
    if (c >= 'A' && c <= 'Z') return static_cast<uint8_t>(c - 'A');
    if (c >= 'a' && c <= 'z') return static_cast<uint8_t>(26U + (c - 'a'));
    if (c >= '0' && c <= '9') return static_cast<uint8_t>(52U + (c - '0'));
    if (c == '+' || c == '-') return 62U;
    if (c == '/' || c == '_') return 63U;
    return kBase64Invalid;
}

bool decode_base64_exact(std::string_view b64, std::vector<uint8_t>& out) {
    out.clear();
    if (b64.empty() || (b64.size() % kBase64QuantumChars) == 1U) return false;
    uint32_t acc = 0U;
    uint32_t bits = 0U;
    size_t pad_count = 0U;
    for (unsigned char ch : b64) {
        if (ch == '=') {
            ++pad_count;
            if (pad_count > kBase64MaxPadChars) return false;
            continue;
        }
        if (pad_count > 0U) return false;
        const uint8_t v = base64_val(ch);
        if (v == kBase64Invalid) return false;
        acc = (acc << kBase64BitsPerChar) | v;
        bits += kBase64BitsPerChar;
        if (bits >= kBitsPerByte) {
            bits -= kBitsPerByte;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFU));
        }
    }
    if (pad_count > 0U) {
        if ((b64.size() % kBase64QuantumChars) != 0U) return false;
        if (bits != static_cast<uint32_t>(pad_count) * kBase64PadBitsStep) return false;
    }
    return !out.empty();
}

bool is_valid_csp_base64_value(std::string_view val) noexcept {
    if (val.empty()) return false;
    size_t pad_count = 0U;
    size_t data_chars = 0U;
    for (unsigned char ch : val) {
        if (ch == '=') {
            ++pad_count;
            if (pad_count > kBase64MaxPadChars) return false;
            continue;
        }
        if (pad_count > 0U) return false;
        if (base64_val(ch) == kBase64Invalid) return false;
        ++data_chars;
    }
    return data_chars > 0U;
}

bool ascii_eq_ci_sv(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0U; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca + kAsciiLowerDelta);
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + kAsciiLowerDelta);
        if (ca != cb) return false;
    }
    return true;
}

bool extract_valid_csp_nonce(std::string_view expr, std::string_view& out_nonce) noexcept {
    if (expr.size() <= kCspNonceOverheadLen || expr.front() != '\'' || expr.back() != '\'') {
        return false;
    }
    if (!ascii_eq_ci_sv(expr.substr(0U, kCspNoncePrefixLen), "'nonce-")) return false;
    const std::string_view nonce_val =
        expr.substr(kCspNoncePrefixLen, expr.size() - kCspNonceOverheadLen);
    if (!is_valid_csp_base64_value(nonce_val)) return false;
    out_nonce = nonce_val;
    return true;
}

bool extract_valid_csp_hash(std::string_view expr, std::string_view& out_hash_tok) {
    if (expr.size() < kCspHashMinLen || expr.front() != '\'' || expr.back() != '\'') {
        return false;
    }
    const std::string_view tok = expr.substr(1U, expr.size() - 2U);
    if (tok.find('?') != std::string_view::npos) return false;
    const size_t dash = tok.find('-');
    if (dash == std::string_view::npos) return false;
    const std::string alg = ascii_lower(tok.substr(0U, dash));
    const std::string_view b64 = tok.substr(dash + 1U);
    size_t expected_bytes = 0U;
    if (alg == "sha256") expected_bytes = static_cast<size_t>(GRAVITY_SHA256_DIGEST_SIZE);
    else if (alg == "sha384") expected_bytes = static_cast<size_t>(GRAVITY_SHA384_DIGEST_SIZE);
    else if (alg == "sha512") expected_bytes = static_cast<size_t>(GRAVITY_SHA512_DIGEST_SIZE);
    else return false;
    std::vector<uint8_t> decoded;
    if (!decode_base64_exact(b64, decoded) || decoded.size() != expected_bytes) return false;
    out_hash_tok = tok;
    return true;
}

bool match_hash_token(std::string_view token, const uint8_t* data, size_t len, int* out_alg) {
    const size_t q = token.find('?');
    if (q != std::string_view::npos) token = token.substr(0U, q);
    const size_t dash = token.find('-');
    if (dash == std::string_view::npos) return false;
    const std::string alg = ascii_lower(token.substr(0U, dash));
    const std::string_view b64 = token.substr(dash + 1U);
    std::vector<uint8_t> expected;
    if (!decode_base64_exact(b64, expected)) return false;

    if (alg == "sha256") {
        *out_alg = 256;
        if (expected.size() != GRAVITY_SHA256_DIGEST_SIZE) return false;
        uint8_t got[GRAVITY_SHA256_DIGEST_SIZE]{};
        compute_sha256(data, len, got);
        return timing_safe_equal(got, expected.data(), sizeof(got));
    }
    if (alg == "sha384") {
        *out_alg = 384;
        if (expected.size() != GRAVITY_SHA384_DIGEST_SIZE) return false;
        uint8_t got[GRAVITY_SHA384_DIGEST_SIZE]{};
        compute_sha512_family(data, len, kSha384Init, got, sizeof(got));
        return timing_safe_equal(got, expected.data(), sizeof(got));
    }
    if (alg == "sha512") {
        *out_alg = 512;
        if (expected.size() != GRAVITY_SHA512_DIGEST_SIZE) return false;
        uint8_t got[GRAVITY_SHA512_DIGEST_SIZE]{};
        compute_sha512_family(data, len, kSha512Init, got, sizeof(got));
        return timing_safe_equal(got, expected.data(), sizeof(got));
    }
    *out_alg = 0;
    return false;
}

/* W3C CSP3 §6.7.2.5: Scheme-part match allows upgrading http->https and ws->wss. */
bool csp_scheme_matches(std::string_view policy_scheme, std::string_view target_scheme) noexcept {
    if (policy_scheme == target_scheme) return true;
    if (policy_scheme == "http" && target_scheme == "https") return true;
    if (policy_scheme == "ws" && target_scheme == "wss") return true;
    return false;
}

/* W3C CSP3 §6.7.2.5: Host-part match (`*.example.com` requires a subdomain label, not bare apex). */
bool host_matches_pattern(std::string_view pattern, std::string_view target_host) {
    if (pattern == "*") return true;
    if (pattern.starts_with("*.")) {
        const std::string_view suffix = pattern.substr(2U);
        return !suffix.empty() &&
               target_host.size() > suffix.size() &&
               target_host.ends_with(suffix) &&
               target_host[target_host.size() - suffix.size() - 1U] == '.';
    }
    return pattern == target_host;
}

bool match_source_expr(std::string_view expr_in,
                       const GravityOrigin* self_origin,
                       const GravityUrl* target_url) {
    std::string expr = ascii_lower(trim_ws(expr_in));
    if (expr.empty() || expr == "'none'" || expr == "'strict-dynamic'" ||
        expr == "'unsafe-eval'" || expr == "'wasm-unsafe-eval'" ||
        expr == "'unsafe-inline'" || expr.starts_with("'nonce-") ||
        expr.starts_with("'sha256-") || expr.starts_with("'sha384-") ||
        expr.starts_with("'sha512-")) {
        return false;
    }
    const GravityStrSpan sch_sp = gravity_url_scheme(target_url);
    const std::string t_sch = ascii_lower(
        std::string_view(sch_sp.data != nullptr ? sch_sp.data : "", sch_sp.length));
    if (expr == "*") {
        return t_sch != "data" && t_sch != "blob" && t_sch != "filesystem" &&
               t_sch != "javascript" && t_sch != "about";
    }
    if (expr == "'self'") {
        if (self_origin == nullptr || self_origin->is_opaque) return false;
        const GravityOrigin targ = gravity_url_origin(target_url);
        return gravity_origin_same(self_origin, &targ);
    }
    if (expr.back() == ':') {
        const std::string_view p_sch(expr.data(), expr.size() - 1U);
        return csp_scheme_matches(p_sch, t_sch);
    }

    std::string_view rest = expr;
    std::string_view req_scheme;
    const size_t sc_pos = rest.find("://");
    if (sc_pos != std::string_view::npos) {
        req_scheme = rest.substr(0U, sc_pos);
        rest = rest.substr(sc_pos + 3U);
        if (!csp_scheme_matches(req_scheme, t_sch)) return false;
    } else if (self_origin != nullptr && !self_origin->is_opaque) {
        const std::string self_s = ascii_lower(
            std::string_view(self_origin->scheme.data, self_origin->scheme.length));
        if (!csp_scheme_matches(self_s, t_sch)) return false;
    }

    std::string_view host_port = rest;
    std::string_view req_path;
    const size_t slash = rest.find('/');
    if (slash != std::string_view::npos) {
        host_port = rest.substr(0U, slash);
        req_path = rest.substr(slash);
    }

    std::string_view req_host = host_port;
    std::string_view req_port;
    const size_t rcolon = host_port.rfind(':');
    if (rcolon != std::string_view::npos && host_port.find(']') == std::string_view::npos) {
        req_host = host_port.substr(0U, rcolon);
        req_port = host_port.substr(rcolon + 1U);
    }

    const GravityStrSpan th_sp = gravity_url_hostname(target_url);
    const std::string t_host = ascii_lower(
        std::string_view(th_sp.data != nullptr ? th_sp.data : "", th_sp.length));
    if (!host_matches_pattern(req_host, t_host)) return false;

    const GravityOrigin targ = gravity_url_origin(target_url);
    if (req_port.empty()) {
        /* W3C CSP3 §6.7.2.5: omitted port matches only the default port for the target scheme. */
        const uint16_t def_port = default_port_for_scheme_lower(t_sch);
        if (def_port != GRAVITY_URL_DEFAULT_PORT_NONE &&
            !targ.is_opaque && targ.port != def_port) {
            return false;
        }
    } else if (req_port != "*") {
        int64_t rp = 0LL;
        if (!parse_saturating_u64_digits(req_port, static_cast<int64_t>(GRAVITY_URL_MAX_PORT) + 1LL, rp) ||
            rp > static_cast<int64_t>(GRAVITY_URL_MAX_PORT)) {
            return false;
        }
        const uint16_t target_port = targ.port;
        const bool upgraded_default =
            !req_scheme.empty() && req_scheme != t_sch &&
            static_cast<uint16_t>(rp) == default_port_for_scheme_lower(req_scheme) &&
            target_port == default_port_for_scheme_lower(t_sch);
        if (targ.is_opaque || (!upgraded_default && target_port != static_cast<uint16_t>(rp))) {
            return false;
        }
    }

    if (!req_path.empty() && req_path != "/") {
        const GravityStrSpan tp_sp = gravity_url_pathname(target_url);
        const std::string_view t_path(tp_sp.data != nullptr ? tp_sp.data : "/", tp_sp.length);
        if (req_path.back() == '/') {
            if (!t_path.starts_with(req_path)) return false;
        } else {
            if (t_path != req_path) return false;
        }
    }
    return true;
}

GravityCspDirectiveKind directive_from_name(std::string_view name_lower, bool& valid) noexcept {
    valid = true;
    if (name_lower == "default-src") return GRAVITY_CSP_DEFAULT_SRC;
    if (name_lower == "script-src") return GRAVITY_CSP_SCRIPT_SRC;
    if (name_lower == "style-src") return GRAVITY_CSP_STYLE_SRC;
    if (name_lower == "img-src") return GRAVITY_CSP_IMG_SRC;
    if (name_lower == "connect-src") return GRAVITY_CSP_CONNECT_SRC;
    if (name_lower == "font-src") return GRAVITY_CSP_FONT_SRC;
    if (name_lower == "object-src") return GRAVITY_CSP_OBJECT_SRC;
    if (name_lower == "frame-ancestors") return GRAVITY_CSP_FRAME_ANCESTORS;
    if (name_lower == "base-uri") return GRAVITY_CSP_BASE_URI;
    if (name_lower == "upgrade-insecure-requests") return GRAVITY_CSP_UPGRADE_INSECURE_REQUESTS;
    valid = false;
    return GRAVITY_CSP_DEFAULT_SRC;
}

bool directive_has_strict_dynamic(const std::vector<std::string>& exprs) {
    for (const std::string& e : exprs) {
        if (ascii_lower(e) == "'strict-dynamic'") return true;
    }
    return false;
}

bool directive_disables_unsafe_inline(const std::vector<std::string>& exprs,
                                      GravityCspDirectiveKind directive) {
    for (const std::string& e : exprs) {
        if (directive == GRAVITY_CSP_SCRIPT_SRC && ascii_lower(e) == "'strict-dynamic'") {
            return true;
        }
        std::string_view dummy;
        if (extract_valid_csp_nonce(e, dummy) || extract_valid_csp_hash(e, dummy)) {
            return true;
        }
    }
    return false;
}

bool is_loopback_or_local(std::string_view host_lower) noexcept {
    return host_lower == "localhost" || host_lower.ends_with(".localhost") ||
           host_lower == "127.0.0.1" || host_lower == "[::1]" || host_lower == "::1";
}

bool is_ip_literal(std::string_view host) noexcept {
    if (host.empty()) return false;
    if (host.front() == '[') return true;
    bool all_v4 = true;
    for (unsigned char c : host) {
        if ((c < '0' || c > '9') && c != '.') {
            all_v4 = false;
            break;
        }
    }
    return all_v4;
}

int64_t days_from_civil(int64_t y, unsigned m, unsigned d) noexcept {
    y -= (m <= 2U) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153U * (m + (m > 2U ? static_cast<unsigned>(-3) : 9U)) + 2U) / 5U + d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097LL + static_cast<int64_t>(doe) - kDaysOffsetEpoch;
}

int month_from_3char(std::string_view m) noexcept {
    const std::string lo = ascii_lower(m);
    if (lo == "jan") return 1;
    if (lo == "feb") return 2;
    if (lo == "mar") return 3;
    if (lo == "apr") return 4;
    if (lo == "may") return 5;
    if (lo == "jun") return 6;
    if (lo == "jul") return 7;
    if (lo == "aug") return 8;
    if (lo == "sep") return 9;
    if (lo == "oct") return 10;
    if (lo == "nov") return 11;
    if (lo == "dec") return 12;
    return 0;
}

} /* namespace */

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + kAsciiLowerDelta);
    }
    return out;
}

std::string trim_ws(std::string_view s) {
    size_t a = 0U;
    size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1U] == ' ' || s[b - 1U] == '\t' || s[b - 1U] == '\r' || s[b - 1U] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

bool find_header_ci(const std::vector<StoredHeader>& headers,
                    std::string_view name_lower,
                    std::string* out_val) {
    for (const StoredHeader& h : headers) {
        if (ascii_lower(h.name) == name_lower) {
            if (out_val != nullptr) *out_val = h.value;
            return true;
        }
    }
    return false;
}

bool contains_token_ci(std::string_view header_val, std::string_view token_lower) {
    size_t pos = 0U;
    while (pos < header_val.size()) {
        const size_t comma = header_val.find(',', pos);
        const std::string item = ascii_lower(trim_ws(
            comma == std::string_view::npos ? header_val.substr(pos)
                                            : header_val.substr(pos, comma - pos)));
        if (item == token_lower) return true;
        if (comma == std::string_view::npos) break;
        pos = comma + 1U;
    }
    return false;
}

bool parse_http_date_sec(std::string_view s, int64_t* out_epoch_sec) noexcept {
    if (out_epoch_sec == nullptr || s.empty()) return false;
    std::vector<std::string_view> tokens;
    size_t pos = 0U;
    while (pos < s.size()) {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == ',' || s[pos] == '-')) {
            ++pos;
        }
        const size_t start = pos;
        while (pos < s.size() && s[pos] != ' ' && s[pos] != '\t' && s[pos] != ',' && s[pos] != '-') {
            ++pos;
        }
        if (pos > start) tokens.push_back(s.substr(start, pos - start));
    }

    int day = -1, month = -1, year = -1, hh = -1, mm = -1, ss = -1;
    auto parse_hms = [&](std::string_view t) noexcept -> bool {
        if (t.size() != 8U || t[2] != ':' || t[5] != ':') return false;
        auto d2 = [](char a, char b) noexcept -> int {
            if (a < '0' || a > '9' || b < '0' || b > '9') return -1;
            return (a - '0') * 10 + (b - '0');
        };
        hh = d2(t[0], t[1]);
        mm = d2(t[3], t[4]);
        ss = d2(t[6], t[7]);
        return hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59 && ss >= 0 && ss <= 60;
    };

    for (std::string_view tok : tokens) {
        if (tok.find(':') != std::string_view::npos && hh < 0) {
            if (!parse_hms(tok)) return false;
            continue;
        }
        if (month < 0 && tok.size() == 3U) {
            const int m = month_from_3char(tok);
            if (m > 0) {
                month = m;
                continue;
            }
        }
        bool all_dig = !tok.empty();
        for (char c : tok) {
            if (c < '0' || c > '9') {
                all_dig = false;
                break;
            }
        }
        if (all_dig) {
            const int v = std::atoi(std::string(tok).c_str());
            if (tok.size() == 4U && year < 0) {
                year = v;
            } else if (day < 0 && v >= 1 && v <= 31) {
                day = v;
            } else if (year < 0 && tok.size() == 2U) {
                year = (v >= 70) ? (1900 + v) : (2000 + v);
            }
        }
    }

    if (day < 1 || day > 31 || month < 1 || month > 12 || year < 1900 || hh < 0) {
        return false;
    }
    const int64_t days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    *out_epoch_sec = days * kSecondsPerDay + static_cast<int64_t>(hh) * kSecondsPerHour +
                     static_cast<int64_t>(mm) * kSecondsPerMinute + static_cast<int64_t>(ss);
    return true;
}

int64_t effective_now_epoch_sec(const GravityClockPort* clock) noexcept {
    const GravityClockPort* eff = (clock != nullptr && clock->wall_epoch_sec != nullptr)
                                      ? clock
                                      : gravity_default_clock_port();
    return eff->wall_epoch_sec(eff->user_ctx);
}

bool is_cors_safelisted_response_header(std::string_view name_lower) noexcept {
    return name_lower == "cache-control" || name_lower == "content-language" ||
           name_lower == "content-length" || name_lower == "content-type" ||
           name_lower == "expires" || name_lower == "last-modified" ||
           name_lower == "pragma";
}

bool cors_allows_preflight_response(const GravityOrigin* request_origin,
                                    const GravityUrl* target_url,
                                    GravityCredentialsMode credentials,
                                    GravityHttpMethod method,
                                    const std::vector<std::string>& req_unsafe_headers,
                                    uint16_t status_code,
                                    const std::vector<StoredHeader>& resp_headers,
                                    int64_t* out_max_age_sec) {
    constexpr uint16_t kHttpOkMax = 299U;
    if (out_max_age_sec != nullptr) *out_max_age_sec = 0;
    if (status_code < GRAVITY_HTTP_STATUS_OK || status_code > kHttpOkMax) return false;
    std::string acao, acac;
    (void)collect_combined_header_ci(resp_headers, "access-control-allow-origin", &acao);
    (void)collect_combined_header_ci(resp_headers, "access-control-allow-credentials", &acac);
    if (gravity_net_validate_cors(request_origin, target_url, credentials,
                                  acao.data(), acao.size(), acac.data(), acac.size()) != GRAVITY_OK) {
        return false;
    }

    const char* mname = "get";
    switch (method) {
        case GRAVITY_HTTP_GET: mname = "get"; break;
        case GRAVITY_HTTP_HEAD: mname = "head"; break;
        case GRAVITY_HTTP_POST: mname = "post"; break;
        case GRAVITY_HTTP_PUT: mname = "put"; break;
        case GRAVITY_HTTP_DELETE: mname = "delete"; break;
        case GRAVITY_HTTP_OPTIONS: mname = "options"; break;
        case GRAVITY_HTTP_PATCH: mname = "patch"; break;
    }
    const bool is_safelist_method = (method == GRAVITY_HTTP_GET || method == GRAVITY_HTTP_HEAD ||
                                     method == GRAVITY_HTTP_POST);
    std::string acam;
    (void)collect_combined_header_ci(resp_headers, "access-control-allow-methods", &acam);
    if (!is_safelist_method) {
        const bool wildcard_ok = (credentials != GRAVITY_CREDENTIALS_INCLUDE &&
                                  contains_token_ci(acam, "*"));
        if (!wildcard_ok && !contains_token_ci(acam, mname)) {
            return false;
        }
    }

    if (!req_unsafe_headers.empty()) {
        std::string acah;
        (void)collect_combined_header_ci(resp_headers, "access-control-allow-headers", &acah);
        const bool wildcard_hdr_ok = (credentials != GRAVITY_CREDENTIALS_INCLUDE &&
                                      contains_token_ci(acah, "*"));
        for (const std::string& h : req_unsafe_headers) {
            const std::string h_lo = ascii_lower(h);
            /* WHATWG Fetch §4.9: wildcard '*' NEVER covers Authorization in preflight. */
            const bool allowed_by_wildcard = wildcard_hdr_ok && (h_lo != "authorization");
            if (!allowed_by_wildcard && !contains_token_ci(acah, h_lo)) {
                return false;
            }
        }
    }

    if (out_max_age_sec != nullptr) {
        std::string ma;
        if (find_header_ci(resp_headers, "access-control-max-age", &ma)) {
            const std::string trimmed = trim_ws(ma);
            int64_t val = 0;
            if (parse_saturating_u64_digits(trimmed, GRAVITY_NET_MAX_CORS_MAX_AGE_SEC, val)) {
                *out_max_age_sec = val;
            }
        }
    }
    return true;
}

} /* namespace gravity::net_internal */

struct SingleCspPolicy {
    std::unordered_map<int, std::vector<std::string>> directives;
};

struct GravityCspPolicy {
    const GravityAllocator* allocator = nullptr;
    GravityOrigin self_origin{};
    bool has_self = false;
    std::string self_scheme;
    std::string self_host;
    std::vector<SingleCspPolicy> policies;
};

struct GravityHstsStore {
    struct Entry {
        int64_t expires_epoch_sec = 0;
        bool include_subdomains = false;
    };
    const GravityAllocator* allocator = nullptr;
    const GravityClockPort* clock = nullptr;
    std::unordered_map<std::string, Entry> domains;
};

extern "C" {

GravityStatus gravity_net_validate_cors(const GravityOrigin* request_origin,
                                        const GravityUrl* target_url,
                                        GravityCredentialsMode credentials,
                                        const char* acao_value,
                                        size_t acao_len,
                                        const char* acac_value,
                                        size_t acac_len) {
    if (target_url == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityOrigin target_origin = gravity_url_origin(target_url);
    if (request_origin != nullptr && gravity_origin_same(request_origin, &target_origin)) {
        return GRAVITY_OK;
    }

    if (acao_value == nullptr || acao_len == 0U) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    const std::string acao = gravity::net_internal::trim_ws(std::string_view(acao_value, acao_len));
    if (acao.empty() || acao.find(',') != std::string::npos) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }

    if (credentials == GRAVITY_CREDENTIALS_INCLUDE) {
        if (acao == "*") {
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }
        /* WHATWG Fetch §4.9 step 4: Access-Control-Allow-Credentials is byte-identical to "true". */
        const std::string acac =
            (acac_value != nullptr && acac_len > 0U)
                ? gravity::net_internal::trim_ws(std::string_view(acac_value, acac_len))
                : std::string{};
        if (acac != "true") {
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }
    }

    if (acao == "*") {
        return GRAVITY_OK;
    }
    if (request_origin == nullptr) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    if (request_origin->is_opaque) {
        return (acao == "null") ? GRAVITY_OK : GRAVITY_ERR_SECURITY_BLOCKED;
    }

    /* WHATWG Fetch §4.9 step 3: ACAO must exactly match serialized request origin (no path/slash). */
    const std::string expected_origin = gravity::net_internal::serialize_origin_exact(*request_origin);
    return (acao == expected_origin) ? GRAVITY_OK : GRAVITY_ERR_SECURITY_BLOCKED;
}

bool gravity_net_is_public_suffix(const char* domain, size_t len) {
    if (domain == nullptr || len == 0U) return true;
    const std::string lo = gravity::net_internal::ascii_lower(std::string_view(domain, len));
    return std::binary_search(gravity::net_internal::kPublicSuffixes.begin(),
                              gravity::net_internal::kPublicSuffixes.end(),
                              std::string_view(lo));
}

bool gravity_net_is_mixed_content(const GravityUrl* parent_url, const GravityUrl* subresource_url) {
    if (parent_url == nullptr || subresource_url == nullptr) return false;
    const GravityStrSpan psch = gravity_url_scheme(parent_url);
    const std::string p_scheme = gravity::net_internal::ascii_lower(
        std::string_view(psch.data != nullptr ? psch.data : "", psch.length));
    if (p_scheme != "https" && p_scheme != "wss") return false;

    const GravityStrSpan ssch = gravity_url_scheme(subresource_url);
    const std::string s_scheme = gravity::net_internal::ascii_lower(
        std::string_view(ssch.data != nullptr ? ssch.data : "", ssch.length));
    if (s_scheme != "http" && s_scheme != "ws") return false;

    const GravityStrSpan shost = gravity_url_hostname(subresource_url);
    const std::string host_lo = gravity::net_internal::ascii_lower(
        std::string_view(shost.data != nullptr ? shost.data : "", shost.length));
    if (gravity::net_internal::is_loopback_or_local(host_lo)) return false;
    return true;
}

bool gravity_net_verify_integrity(const char* integrity_attr,
                                  size_t attr_len,
                                  const uint8_t* data,
                                  size_t data_len) {
    if (integrity_attr == nullptr || attr_len == 0U) return true;
    if (data == nullptr && data_len > 0U) return false;

    const std::string_view sv(integrity_attr, attr_len);
    int best_alg = 0;
    std::vector<std::string_view> tokens;
    size_t pos = 0U;
    while (pos < sv.size()) {
        while (pos < sv.size() && (sv[pos] == ' ' || sv[pos] == '\t' || sv[pos] == '\r' || sv[pos] == '\n')) {
            ++pos;
        }
        const size_t start = pos;
        while (pos < sv.size() && sv[pos] != ' ' && sv[pos] != '\t' && sv[pos] != '\r' && sv[pos] != '\n') {
            ++pos;
        }
        if (pos > start) {
            const std::string_view tok = sv.substr(start, pos - start);
            const size_t dash = tok.find('-');
            if (dash != std::string_view::npos) {
                const std::string alg = gravity::net_internal::ascii_lower(tok.substr(0U, dash));
                int rank = 0;
                if (alg == "sha512") rank = 512;
                else if (alg == "sha384") rank = 384;
                else if (alg == "sha256") rank = 256;
                if (rank > 0) {
                    if (rank > best_alg) best_alg = rank;
                    tokens.push_back(tok);
                }
            }
        }
    }
    if (best_alg == 0) return true; /* No valid known hash algorithm metadata */
    const uint8_t dummy = 0U;
    const uint8_t* ptr = (data != nullptr) ? data : &dummy;
    for (std::string_view tok : tokens) {
        int alg_rank = 0;
        const bool ok = gravity::net_internal::match_hash_token(tok, ptr, data_len, &alg_rank);
        if (alg_rank == best_alg && ok) return true;
    }
    return false;
}

GravityReferrerPolicy gravity_net_referrer_policy_from_header(const char* value, size_t len) {
    if (value == nullptr || len == 0U) return GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    const std::string_view sv(value, len);
    GravityReferrerPolicy chosen = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    size_t pos = 0U;
    while (pos < sv.size()) {
        const size_t comma = sv.find(',', pos);
        const std::string tok = gravity::net_internal::ascii_lower(gravity::net_internal::trim_ws(
            comma == std::string_view::npos ? sv.substr(pos) : sv.substr(pos, comma - pos)));
        if (tok == "no-referrer") chosen = GRAVITY_REFERRER_NO_REFERRER;
        else if (tok == "no-referrer-when-downgrade") chosen = GRAVITY_REFERRER_NO_REFERRER_WHEN_DOWNGRADE;
        else if (tok == "origin") chosen = GRAVITY_REFERRER_ORIGIN;
        else if (tok == "origin-when-cross-origin") chosen = GRAVITY_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN;
        else if (tok == "same-origin") chosen = GRAVITY_REFERRER_SAME_ORIGIN;
        else if (tok == "strict-origin") chosen = GRAVITY_REFERRER_STRICT_ORIGIN;
        else if (tok == "strict-origin-when-cross-origin") chosen = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
        else if (tok == "unsafe-url") chosen = GRAVITY_REFERRER_UNSAFE_URL;
        if (comma == std::string_view::npos) break;
        pos = comma + 1U;
    }
    return chosen;
}

GravityStatus gravity_net_format_referrer(GravityReferrerPolicy policy,
                                          const GravityUrl* referrer_url,
                                          const GravityUrl* target_url,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_referer) {
    if (out_referer == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_referer = GravityOwnedBuffer{};
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    if (referrer_url == nullptr || target_url == nullptr ||
        policy == GRAVITY_REFERRER_NO_REFERRER) {
        return GRAVITY_OK;
    }
    const GravityStrSpan rsch_sp = gravity_url_scheme(referrer_url);
    const std::string rsch = gravity::net_internal::ascii_lower(
        std::string_view(rsch_sp.data != nullptr ? rsch_sp.data : "", rsch_sp.length));
    if (rsch != "http" && rsch != "https") return GRAVITY_OK;

    const GravityOrigin rorig = gravity_url_origin(referrer_url);
    const GravityOrigin torig = gravity_url_origin(target_url);
    const GravityStrSpan tsch_sp = gravity_url_scheme(target_url);
    const std::string tsch = gravity::net_internal::ascii_lower(
        std::string_view(tsch_sp.data != nullptr ? tsch_sp.data : "", tsch_sp.length));

    const bool is_same_origin = gravity_origin_same(&rorig, &torig);
    const bool ref_https = (rsch == "https");
    const bool targ_trustworthy = (tsch == "https" || tsch == "wss");
    const bool is_downgrade = ref_https && !targ_trustworthy;

    auto build_origin_only = [&]() -> std::string {
        const GravityStrSpan hsp = gravity_url_host(referrer_url);
        std::string s = rsch + "://";
        s.append(hsp.data != nullptr ? hsp.data : "", hsp.length);
        s.push_back('/');
        return s;
    };
    auto build_full_stripped = [&]() -> std::string {
        const GravityStrSpan hsp = gravity_url_host(referrer_url);
        const GravityStrSpan psp = gravity_url_pathname(referrer_url);
        const GravityStrSpan qsp = gravity_url_search(referrer_url);
        std::string s = rsch + "://";
        s.append(hsp.data != nullptr ? hsp.data : "", hsp.length);
        s.append(psp.data != nullptr && psp.length > 0U ? psp.data : "/",
                 psp.data != nullptr && psp.length > 0U ? psp.length : 1U);
        if (qsp.data != nullptr && qsp.length > 0U) s.append(qsp.data, qsp.length);
        return s;
    };

    std::string out_s;
    switch (policy) {
        case GRAVITY_REFERRER_NO_REFERRER:
            return GRAVITY_OK;
        case GRAVITY_REFERRER_UNSAFE_URL:
            out_s = build_full_stripped();
            break;
        case GRAVITY_REFERRER_ORIGIN:
            out_s = build_origin_only();
            break;
        case GRAVITY_REFERRER_SAME_ORIGIN:
            if (!is_same_origin) return GRAVITY_OK;
            out_s = build_full_stripped();
            break;
        case GRAVITY_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN:
            out_s = is_same_origin ? build_full_stripped() : build_origin_only();
            break;
        case GRAVITY_REFERRER_NO_REFERRER_WHEN_DOWNGRADE:
            if (is_downgrade) return GRAVITY_OK;
            out_s = build_full_stripped();
            break;
        case GRAVITY_REFERRER_STRICT_ORIGIN:
            if (is_downgrade) return GRAVITY_OK;
            out_s = build_origin_only();
            break;
        case GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN:
        default:
            if (is_same_origin) {
                out_s = build_full_stripped();
            } else {
                if (is_downgrade) return GRAVITY_OK;
                out_s = build_origin_only();
            }
            break;
    }

    auto* mem = static_cast<uint8_t*>(
        gravity_alloc_aligned(alloc, out_s.size() + 1U, alignof(uint8_t)));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(mem, out_s.data(), out_s.size());
    mem[out_s.size()] = '\0';
    out_referer->allocator = alloc;
    out_referer->data = mem;
    out_referer->length = out_s.size();
    out_referer->capacity = out_s.size() + 1U;
    return GRAVITY_OK;
}

GravityHstsStore* gravity_net_hsts_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHstsStore), alignof(GravityHstsStore));
    if (mem == nullptr) return nullptr;
    auto* st = new (mem) GravityHstsStore();
    st->allocator = alloc;
    st->clock = gravity_default_clock_port();
    return st;
}

void gravity_net_hsts_destroy(GravityHstsStore* store) {
    if (store == nullptr) return;
    const GravityAllocator* alloc = store->allocator;
    store->~GravityHstsStore();
    gravity_free_aligned(alloc, store, sizeof(GravityHstsStore), alignof(GravityHstsStore));
}

void gravity_net_hsts_set_clock(GravityHstsStore* store, const GravityClockPort* clock) {
    if (store == nullptr) return;
    store->clock = (clock != nullptr) ? clock : gravity_default_clock_port();
}

GravityStatus gravity_net_hsts_process_header(GravityHstsStore* store,
                                              const GravityUrl* url,
                                              const char* header_value,
                                              size_t len) {
    if (store == nullptr || url == nullptr || (header_value == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityStrSpan sch = gravity_url_scheme(url);
    if (!gravity_str_eq_ascii_ci(sch, {"https", 5U})) {
        return GRAVITY_OK; /* RFC 6797 §7.2: HSTS headers accepted ONLY over HTTPS */
    }
    const GravityStrSpan hsp = gravity_url_hostname(url);
    const std::string host = gravity::net_internal::ascii_lower(
        std::string_view(hsp.data != nullptr ? hsp.data : "", hsp.length));
    if (host.empty() || gravity::net_internal::is_ip_literal(host)) return GRAVITY_OK;

    bool has_max_age = false;
    int64_t max_age = 0;
    bool inc_sub = false;
    const std::string_view sv(header_value != nullptr ? header_value : "", len);
    size_t pos = 0U;
    while (pos < sv.size()) {
        const size_t semi = sv.find(';', pos);
        const std::string dir = gravity::net_internal::trim_ws(
            semi == std::string_view::npos ? sv.substr(pos) : sv.substr(pos, semi - pos));
        pos = (semi == std::string_view::npos) ? sv.size() : (semi + 1U);
        if (dir.empty()) continue;
        const size_t eq = dir.find('=');
        const std::string k = gravity::net_internal::ascii_lower(
            gravity::net_internal::trim_ws(eq == std::string::npos ? dir : dir.substr(0U, eq)));
        if (k == "includesubdomains") {
            inc_sub = true;
        } else if (k == "max-age" && eq != std::string::npos) {
            constexpr int64_t kMaxHstsAgeSec = static_cast<int64_t>(INT32_MAX);
            std::string v = gravity::net_internal::trim_ws(dir.substr(eq + 1U));
            if (v.size() >= 2U && v.front() == '"' && v.back() == '"') {
                v = v.substr(1U, v.size() - 2U);
            }
            if (gravity::net_internal::parse_saturating_u64_digits(v, kMaxHstsAgeSec, max_age)) {
                has_max_age = true;
            }
        }
    }
    if (!has_max_age) return GRAVITY_OK;
    if (max_age <= 0) {
        store->domains.erase(host);
        return GRAVITY_OK;
    }
    const int64_t now = gravity::net_internal::effective_now_epoch_sec(store->clock);
    store->domains[host] = GravityHstsStore::Entry{now + max_age, inc_sub};
    return GRAVITY_OK;
}

bool gravity_net_hsts_should_upgrade(const GravityHstsStore* store, const GravityUrl* url) {
    if (store == nullptr || url == nullptr) return false;
    const GravityStrSpan sch = gravity_url_scheme(url);
    if (!gravity_str_eq_ascii_ci(sch, {"http", 4U})) return false;
    const GravityStrSpan hsp = gravity_url_hostname(url);
    std::string host = gravity::net_internal::ascii_lower(
        std::string_view(hsp.data != nullptr ? hsp.data : "", hsp.length));
    if (host.empty() || gravity::net_internal::is_ip_literal(host)) return false;

    const int64_t now = gravity::net_internal::effective_now_epoch_sec(store->clock);
    bool exact = true;
    while (!host.empty()) {
        auto it = store->domains.find(host);
        if (it != store->domains.end() && it->second.expires_epoch_sec > now &&
            (exact || it->second.include_subdomains)) {
            return true;
        }
        const size_t dot = host.find('.');
        if (dot == std::string::npos) break;
        host = host.substr(dot + 1U);
        exact = false;
    }
    return false;
}

GravityStatus gravity_csp_parse(const char* header_value,
                                size_t len,
                                const GravityUrl* self_url,
                                const GravityAllocator* allocator,
                                GravityCspPolicy** out_policy) {
    if (out_policy == nullptr || (header_value == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_policy = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCspPolicy), alignof(GravityCspPolicy));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* policy = new (mem) GravityCspPolicy();
    policy->allocator = alloc;
    if (self_url != nullptr) {
        const GravityOrigin o = gravity_url_origin(self_url);
        if (!o.is_opaque) {
            policy->has_self = true;
            policy->self_scheme.assign(o.scheme.data, o.scheme.length);
            policy->self_host.assign(o.host.data, o.host.length);
            policy->self_origin.scheme = GravityStrSpan{policy->self_scheme.data(), policy->self_scheme.size()};
            policy->self_origin.host = GravityStrSpan{policy->self_host.data(), policy->self_host.size()};
            policy->self_origin.port = o.port;
            policy->self_origin.is_opaque = false;
        }
    }

    /* W3C CSP3 §3.1: Parse serialized CSP list separated by commas; all policies are intersected. */
    const std::string_view full_sv(header_value != nullptr ? header_value : "", len);
    size_t list_pos = 0U;
    while (list_pos <= full_sv.size() &&
           policy->policies.size() < gravity::net_internal::kMaxCspPoliciesPerHeader) {
        const size_t comma = full_sv.find(',', list_pos);
        const std::string_view sv =
            (comma == std::string_view::npos)
                ? full_sv.substr(list_pos)
                : full_sv.substr(list_pos, comma - list_pos);
        SingleCspPolicy single{};
        size_t pos = 0U;
        while (pos < sv.size()) {
            const size_t semi = sv.find(';', pos);
            const std::string dir_str = gravity::net_internal::trim_ws(
                sv.substr(pos, semi == std::string_view::npos ? (sv.size() - pos) : (semi - pos)));
            pos = (semi == std::string_view::npos) ? sv.size() : (semi + 1U);
            if (dir_str.empty()) continue;

            size_t sp = 0U;
            while (sp < dir_str.size() && dir_str[sp] != ' ' && dir_str[sp] != '\t' &&
                   dir_str[sp] != '\r' && dir_str[sp] != '\n' && dir_str[sp] != '\f') {
                ++sp;
            }
            const std::string dir_name = gravity::net_internal::ascii_lower(
                std::string_view(dir_str).substr(0U, sp));
            bool valid_dir = false;
            const GravityCspDirectiveKind kind =
                gravity::net_internal::directive_from_name(dir_name, valid_dir);
            if (!valid_dir) continue;

            /* W3C CSP3 §3.2.1: duplicate directives within a single policy are ignored. */
            if (single.directives.contains(static_cast<int>(kind))) continue;

            std::vector<std::string> exprs;
            size_t p = sp;
            while (p < dir_str.size()) {
                while (p < dir_str.size() &&
                       (dir_str[p] == ' ' || dir_str[p] == '\t' || dir_str[p] == '\r' ||
                        dir_str[p] == '\n' || dir_str[p] == '\f')) {
                    ++p;
                }
                const size_t s = p;
                while (p < dir_str.size() && dir_str[p] != ' ' && dir_str[p] != '\t' &&
                       dir_str[p] != '\r' && dir_str[p] != '\n' && dir_str[p] != '\f') {
                    ++p;
                }
                if (p > s) exprs.emplace_back(dir_str.substr(s, p - s));
            }
            single.directives[static_cast<int>(kind)] = std::move(exprs);
        }
        if (!single.directives.empty()) {
            policy->policies.push_back(std::move(single));
        }
        if (comma == std::string_view::npos) break;
        list_pos = comma + 1U;
    }

    *out_policy = policy;
    return GRAVITY_OK;
}

void gravity_csp_destroy(GravityCspPolicy* policy) {
    if (policy == nullptr) return;
    const GravityAllocator* alloc = policy->allocator;
    policy->~GravityCspPolicy();
    gravity_free_aligned(alloc, policy, sizeof(GravityCspPolicy), alignof(GravityCspPolicy));
}

bool gravity_csp_allows_url(const GravityCspPolicy* policy,
                            GravityCspDirectiveKind directive,
                            const GravityUrl* target_url) {
    if (policy == nullptr || target_url == nullptr) return false;
    const GravityOrigin* self_orig = policy->has_self ? &policy->self_origin : nullptr;
    for (const SingleCspPolicy& single : policy->policies) {
        auto it = single.directives.find(static_cast<int>(directive));
        if (it == single.directives.end()) {
            if (directive != GRAVITY_CSP_BASE_URI && directive != GRAVITY_CSP_FRAME_ANCESTORS &&
                directive != GRAVITY_CSP_UPGRADE_INSECURE_REQUESTS) {
                it = single.directives.find(static_cast<int>(GRAVITY_CSP_DEFAULT_SRC));
            }
            if (it == single.directives.end()) continue;
        }
        const std::vector<std::string>& exprs = it->second;
        if (exprs.empty()) return false;
        if (exprs.size() == 1U && gravity::net_internal::ascii_lower(exprs[0]) == "'none'") {
            return false;
        }
        /* W3C CSP3 §6.6.2: 'strict-dynamic' ignores host, scheme, 'self', and wildcard allowlists in script-src. */
        if (directive == GRAVITY_CSP_SCRIPT_SRC &&
            gravity::net_internal::directive_has_strict_dynamic(exprs)) {
            return false;
        }
        bool matched = false;
        for (const std::string& expr : exprs) {
            if (gravity::net_internal::ascii_lower(expr) == "'none'") continue;
            if (gravity::net_internal::match_source_expr(expr, self_orig, target_url)) {
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    return true;
}

bool gravity_csp_allows_inline_ex(const GravityCspPolicy* policy,
                                  GravityCspDirectiveKind directive,
                                  const char* nonce,
                                  size_t nonce_len,
                                  const char* inline_content,
                                  size_t content_len) {
    if (policy == nullptr) return false;
    const std::string_view nonce_sv(nonce != nullptr ? nonce : "", nonce_len);
    const uint8_t* cptr = reinterpret_cast<const uint8_t*>(inline_content != nullptr ? inline_content : "");

    for (const SingleCspPolicy& single : policy->policies) {
        auto it = single.directives.find(static_cast<int>(directive));
        if (it == single.directives.end()) {
            it = single.directives.find(static_cast<int>(GRAVITY_CSP_DEFAULT_SRC));
            if (it == single.directives.end()) continue;
        }
        const std::vector<std::string>& exprs = it->second;
        if (exprs.empty()) return false;
        if (exprs.size() == 1U && gravity::net_internal::ascii_lower(exprs[0]) == "'none'") {
            return false;
        }
        const bool unsafe_disabled =
            gravity::net_internal::directive_disables_unsafe_inline(exprs, directive);
        bool allowed = false;
        for (const std::string& expr : exprs) {
            const std::string lo = gravity::net_internal::ascii_lower(expr);
            if (lo == "'none'") continue;
            if (lo == "'unsafe-inline'" && !unsafe_disabled) {
                allowed = true;
                break;
            }
            std::string_view expected_nonce;
            if (!nonce_sv.empty() &&
                gravity::net_internal::extract_valid_csp_nonce(expr, expected_nonce) &&
                expected_nonce.size() == nonce_sv.size() &&
                gravity::net_internal::timing_safe_equal(
                    reinterpret_cast<const uint8_t*>(expected_nonce.data()),
                    reinterpret_cast<const uint8_t*>(nonce_sv.data()),
                    nonce_sv.size())) {
                allowed = true;
                break;
            }
            std::string_view hash_tok;
            if (inline_content != nullptr &&
                gravity::net_internal::extract_valid_csp_hash(expr, hash_tok)) {
                int alg = 0;
                if (gravity::net_internal::match_hash_token(hash_tok, cptr, content_len, &alg)) {
                    allowed = true;
                    break;
                }
            }
        }
        if (!allowed) return false;
    }
    return true;
}

bool gravity_csp_allows_inline(const GravityCspPolicy* policy,
                               GravityCspDirectiveKind directive,
                               const char* nonce,
                               size_t nonce_len) {
    return gravity_csp_allows_inline_ex(policy, directive, nonce, nonce_len, nullptr, 0U);
}

bool gravity_csp_allows_eval(const GravityCspPolicy* policy) {
    if (policy == nullptr) return true;
    for (const SingleCspPolicy& single : policy->policies) {
        auto it = single.directives.find(static_cast<int>(GRAVITY_CSP_SCRIPT_SRC));
        if (it == single.directives.end()) {
            it = single.directives.find(static_cast<int>(GRAVITY_CSP_DEFAULT_SRC));
            if (it == single.directives.end()) continue;
        }
        const std::vector<std::string>& exprs = it->second;
        if (exprs.empty()) return false;
        if (exprs.size() == 1U && gravity::net_internal::ascii_lower(exprs[0]) == "'none'") {
            return false;
        }
        bool allowed = false;
        for (const std::string& expr : exprs) {
            const std::string lo = gravity::net_internal::ascii_lower(expr);
            if (lo == "'none'") continue;
            if (lo == "'unsafe-eval'" || lo == "'wasm-unsafe-eval'") {
                allowed = true;
                break;
            }
        }
        if (!allowed) return false;
    }
    return true;
}

bool gravity_csp_has_upgrade_insecure_requests(const GravityCspPolicy* policy) {
    if (policy == nullptr) return false;
    for (const SingleCspPolicy& single : policy->policies) {
        if (single.directives.contains(static_cast<int>(GRAVITY_CSP_UPGRADE_INSECURE_REQUESTS))) {
            return true;
        }
    }
    return false;
}

} /* extern "C" */
