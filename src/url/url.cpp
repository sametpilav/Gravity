#include "gravity/url/url.h"
#include "gravity/encoding/encoding.h"
#include "url_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr uint32_t kMaxIpv4Octet = 255U;
constexpr size_t kIpv6GroupCount = 8U;

uint8_t to_lower(uint8_t c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<uint8_t>(c + ('a' - 'A'));
    }
    return c;
}

bool is_ascii_alpha(uint8_t c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool is_ascii_digit(uint8_t c) noexcept {
    return c >= '0' && c <= '9';
}

bool is_ascii_hex(uint8_t c) noexcept {
    return is_ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_scheme_char(uint8_t c) noexcept {
    return is_ascii_alpha(c) || is_ascii_digit(c) || c == '+' || c == '-' || c == '.';
}

uint16_t special_scheme_default_port(std::string_view scheme) noexcept {
    if (scheme == "http" || scheme == "ws") {
        return static_cast<uint16_t>(GRAVITY_URL_HTTP_PORT);
    }
    if (scheme == "https" || scheme == "wss") {
        return static_cast<uint16_t>(GRAVITY_URL_HTTPS_PORT);
    }
    if (scheme == "ftp") {
        return static_cast<uint16_t>(GRAVITY_URL_FTP_PORT);
    }
    return static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
}

bool is_special_scheme(std::string_view scheme) noexcept {
    return scheme == "http" || scheme == "https" || scheme == "ws" ||
           scheme == "wss" || scheme == "ftp" || scheme == "file";
}

bool is_c0_or_space(uint8_t c) noexcept {
    return c <= 0x20U;
}

bool is_forbidden_host_char(uint8_t c) noexcept {
    return c == '\0' || c == '\t' || c == '\n' || c == '\r' || c == ' ' ||
           c == '#' || c == '/' || c == ':' || c == '<' || c == '>' ||
           c == '?' || c == '@' || c == '[' || c == '\\' || c == ']' ||
           c == '^' || c == '|';
}

bool needs_percent_encode_userinfo(uint8_t c) noexcept {
    if (c <= 0x1FU || c >= 0x7FU) return true;
    switch (c) {
        case ' ': case '"': case '<': case '>': case '`':
        case '#': case '?': case '{': case '}':
        case '/': case ':': case ';': case '=': case '@':
        case '[': case '\\': case ']': case '^': case '|':
            return true;
        default:
            return false;
    }
}

bool needs_percent_encode_path(uint8_t c) noexcept {
    if (c <= 0x1FU || c >= 0x7FU) return true;
    switch (c) {
        case ' ': case '"': case '<': case '>': case '`':
        case '#': case '?': case '^': case '{': case '}':
            return true;
        default:
            return false;
    }
}

bool needs_percent_encode_query(uint8_t c, bool special) noexcept {
    if (c <= 0x1FU || c >= 0x7FU) return true;
    if (c == ' ' || c == '"' || c == '#' || c == '<' || c == '>') return true;
    if (special && c == '\'') return true;
    return false;
}

bool needs_percent_encode_fragment(uint8_t c) noexcept {
    return c <= 0x1FU || c >= 0x7FU || c == ' ' || c == '"' || c == '<' || c == '>' || c == '`';
}

void append_pct(std::string& dst, uint8_t b) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    dst.push_back('%');
    dst.push_back(kHex[(b >> 4U) & 0x0FU]);
    dst.push_back(kHex[b & 0x0FU]);
}

std::string percent_encode_str(std::string_view s, bool (*pred)(uint8_t)) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (pred(c)) {
            append_pct(out, c);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string percent_encode_query_str(std::string_view s, bool special) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (needs_percent_encode_query(c, special)) {
            append_pct(out, c);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string percent_encode_query_ex(std::string_view s,
                                    bool special,
                                    std::string_view scheme,
                                    GravityEncodingId encoding,
                                    const GravityAllocator* alloc) {
    GravityEncodingId eff = gravity_encoding_get_output_encoding(encoding);
    if (!special || scheme == "ws" || scheme == "wss") {
        eff = GRAVITY_ENC_UTF8;
    }
    if (eff == GRAVITY_ENC_UTF8) {
        return percent_encode_query_str(s, special);
    }
    GravityOwnedBuffer encoded{};
    const GravityEncodeOptions opts{false, true};
    if (gravity_encode_string(eff, s.data(), s.size(), opts, alloc, &encoded) != GRAVITY_OK) {
        gravity_owned_buffer_free(&encoded);
        return percent_encode_query_str(s, special);
    }
    const std::string_view enc_sv(
        encoded.data != nullptr ? reinterpret_cast<const char*>(encoded.data) : "",
        encoded.length);
    std::string out = percent_encode_query_str(enc_sv, special);
    gravity_owned_buffer_free(&encoded);
    return out;
}

std::string strip_tabs_newlines(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c != '\t' && c != '\n' && c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

bool parse_ipv4_number(std::string_view s, uint64_t* out) noexcept {
    if (s.empty()) return false;
    uint32_t base = 10U;
    if (s.size() >= 2U && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16U;
        s = s.substr(2U);
        if (s.empty()) return true; /* WHATWG URL: "0x" parses as 0 */
    } else if (s.size() >= 2U && s[0] == '0') {
        base = 8U;
        s = s.substr(1U);
    }
    uint64_t val = 0U;
    for (unsigned char c : s) {
        uint32_t d = 0U;
        if (base == 10U) {
            if (!is_ascii_digit(c)) return false;
            d = c - '0';
        } else if (base == 8U) {
            if (c < '0' || c > '7') return false;
            d = c - '0';
        } else {
            if (!is_ascii_hex(c)) return false;
            if (is_ascii_digit(c)) d = c - '0';
            else d = 10U + (to_lower(c) - 'a');
        }
        val = val * base + d;
        if (val > UINT32_MAX) return false;
    }
    *out = val;
    return true;
}

bool try_parse_ipv4(std::string_view host, std::string* out_serialized) noexcept {
    std::vector<std::string_view> parts;
    size_t pos = 0U;
    while (pos <= host.size()) {
        const size_t dot = host.find('.', pos);
        if (dot == std::string_view::npos) {
            parts.push_back(host.substr(pos));
            break;
        }
        parts.push_back(host.substr(pos, dot - pos));
        pos = dot + 1U;
    }
    if (!parts.empty() && parts.back().empty()) {
        if (parts.size() > 1U) parts.pop_back();
        else return false;
    }
    if (parts.empty() || parts.size() > 4U) {
        return false;
    }
    std::vector<uint64_t> nums;
    for (std::string_view p : parts) {
        uint64_t n = 0U;
        if (!parse_ipv4_number(p, &n)) {
            return false;
        }
        nums.push_back(n);
    }
    for (size_t i = 0U; i + 1U < nums.size(); ++i) {
        if (nums[i] > kMaxIpv4Octet) return false;
    }
    const uint64_t last_limit = 1ULL << (8U * (5U - nums.size()));
    if (nums.back() >= last_limit) return false;

    uint32_t ipv4 = static_cast<uint32_t>(nums.back());
    for (size_t i = 0U; i + 1U < nums.size(); ++i) {
        ipv4 += static_cast<uint32_t>(nums[i] << (8U * (3U - i)));
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                  (ipv4 >> 24U) & 0xFFU, (ipv4 >> 16U) & 0xFFU,
                  (ipv4 >> 8U) & 0xFFU, ipv4 & 0xFFU);
    *out_serialized = buf;
    return true;
}

bool parse_strict_ipv4_embedded(std::string_view host,
                                std::array<uint32_t, 4>* out_octets) noexcept {
    size_t pos = 0U;
    for (size_t oct = 0U; oct < 4U; ++oct) {
        if (pos >= host.size()) {
            return false;
        }
        const size_t dot = host.find('.', pos);
        if (oct < 3U && dot == std::string_view::npos) {
            return false;
        }
        if (oct == 3U && dot != std::string_view::npos) {
            return false;
        }
        const std::string_view seg =
            dot == std::string_view::npos ? host.substr(pos) : host.substr(pos, dot - pos);
        if (seg.empty() || (seg.size() > 1U && seg[0] == '0')) {
            return false;
        }
        uint32_t val = 0U;
        for (unsigned char c : seg) {
            if (!is_ascii_digit(c)) {
                return false;
            }
            val = val * 10U + static_cast<uint32_t>(c - '0');
            if (val > kMaxIpv4Octet) {
                return false;
            }
        }
        (*out_octets)[oct] = val;
        if (dot != std::string_view::npos) {
            pos = dot + 1U;
        }
    }
    return true;
}

bool parse_and_serialize_ipv6(std::string_view inside_brackets, std::string* out_host) {
    std::array<uint16_t, kIpv6GroupCount> addr{};
    size_t piece_idx = 0U;
    size_t compress_idx = SIZE_MAX;
    size_t pos = 0U;

    if (inside_brackets.size() >= 2U && inside_brackets[0] == ':' && inside_brackets[1] == ':') {
        pos = 2U;
        compress_idx = 0U;
        ++piece_idx;
    } else if (!inside_brackets.empty() && inside_brackets[0] == ':') {
        return false;
    }

    while (pos < inside_brackets.size()) {
        if (piece_idx >= kIpv6GroupCount) return false;
        if (inside_brackets[pos] == ':') {
            if (compress_idx != SIZE_MAX) return false;
            ++pos;
            compress_idx = piece_idx;
            ++piece_idx;
            continue;
        }
        size_t hex_len = 0U;
        uint32_t val = 0U;
        while (pos < inside_brackets.size() && hex_len < 4U &&
               is_ascii_hex(static_cast<uint8_t>(inside_brackets[pos]))) {
            const uint8_t c = static_cast<uint8_t>(inside_brackets[pos]);
            const uint32_t d = is_ascii_digit(c) ? (c - '0') : (10U + to_lower(c) - 'a');
            val = (val << 4U) | d;
            ++pos;
            ++hex_len;
        }
        if (pos < inside_brackets.size() && inside_brackets[pos] == '.') {
            if (hex_len == 0U || piece_idx > kIpv6GroupCount - 2U) return false;
            pos -= hex_len;
            std::array<uint32_t, 4> octets{};
            if (!parse_strict_ipv4_embedded(inside_brackets.substr(pos), &octets)) return false;
            addr[piece_idx++] = static_cast<uint16_t>((octets[0] << 8U) | octets[1]);
            addr[piece_idx++] = static_cast<uint16_t>((octets[2] << 8U) | octets[3]);
            pos = inside_brackets.size();
            break;
        }
        if (pos < inside_brackets.size()) {
            if (inside_brackets[pos] != ':') return false;
            ++pos;
            if (pos == inside_brackets.size()) return false;
        }
        addr[piece_idx++] = static_cast<uint16_t>(val);
    }

    if (compress_idx != SIZE_MAX) {
        const size_t swaps = piece_idx - compress_idx;
        piece_idx = kIpv6GroupCount;
        for (size_t i = 0U; i < swaps; ++i) {
            const uint16_t tmp = addr[compress_idx + swaps - 1U - i];
            addr[compress_idx + swaps - 1U - i] = 0U;
            addr[kIpv6GroupCount - 1U - i] = tmp;
        }
    } else if (piece_idx != kIpv6GroupCount) {
        return false;
    }

    /* RFC 5952 longest zero-run compression */
    size_t best_start = SIZE_MAX;
    size_t best_len = 1U;
    size_t cur_start = SIZE_MAX;
    size_t cur_len = 0U;
    for (size_t i = 0U; i < kIpv6GroupCount; ++i) {
        if (addr[i] == 0U) {
            if (cur_start == SIZE_MAX) cur_start = i;
            ++cur_len;
            if (cur_len > best_len) {
                best_len = cur_len;
                best_start = cur_start;
            }
        } else {
            cur_start = SIZE_MAX;
            cur_len = 0U;
        }
    }

    *out_host = "[";
    bool ignore0 = false;
    for (size_t i = 0U; i < kIpv6GroupCount; ++i) {
        if (ignore0 && addr[i] == 0U) continue;
        ignore0 = false;
        if (best_start == i) {
            out_host->append("::");
            ignore0 = true;
            continue;
        }
        char buf[8]{};
        std::snprintf(buf, sizeof(buf), "%x", addr[i]);
        out_host->append(buf);
        if (i + 1U < kIpv6GroupCount && best_start != i + 1U) {
            out_host->push_back(':');
        }
    }
    out_host->push_back(']');
    return true;
}

bool normalize_host(std::string_view raw, bool is_special, std::string* out_host) {
    if (raw.empty()) {
        out_host->clear();
        return !is_special;
    }
    if (raw.front() == '[') {
        if (raw.back() != ']') return false;
        return parse_and_serialize_ipv6(raw.substr(1U, raw.size() - 2U), out_host);
    }
    if (!is_special) {
        std::string tmp;
        for (unsigned char c : raw) {
            if (is_forbidden_host_char(c)) return false;
            tmp.push_back(static_cast<char>(c));
        }
        *out_host = percent_encode_str(tmp, [](uint8_t c) { return c <= 0x1FU || c >= 0x7FU; });
        return true;
    }

    std::string lower;
    lower.reserve(raw.size());
    for (size_t i = 0U; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '%' && i + 2U < raw.size() &&
            is_ascii_hex(static_cast<uint8_t>(raw[i + 1U])) &&
            is_ascii_hex(static_cast<uint8_t>(raw[i + 2U]))) {
            const uint8_t d1 = is_ascii_digit(static_cast<uint8_t>(raw[i + 1U]))
                                   ? (raw[i + 1U] - '0')
                                   : (10U + to_lower(static_cast<uint8_t>(raw[i + 1U])) - 'a');
            const uint8_t d2 = is_ascii_digit(static_cast<uint8_t>(raw[i + 2U]))
                                   ? (raw[i + 2U] - '0')
                                   : (10U + to_lower(static_cast<uint8_t>(raw[i + 2U])) - 'a');
            c = static_cast<unsigned char>((d1 << 4U) | d2);
            i += 2U;
        }
        if (c == '%' || c <= 0x20U || c == 0x7FU || is_forbidden_host_char(c)) {
            return false;
        }
        lower.push_back(static_cast<char>(to_lower(c)));
    }
    std::string ipv4;
    if (try_parse_ipv4(lower, &ipv4)) {
        *out_host = std::move(ipv4);
        return true;
    }
    auto ends_in_num = [](std::string_view dom) noexcept -> bool {
        size_t e = dom.size();
        if (e > 0U && dom[e - 1U] == '.') --e;
        const std::string_view tr = dom.substr(0U, e);
        if (tr.empty()) return false;
        const size_t dot = tr.rfind('.');
        const std::string_view last = dot == std::string_view::npos ? tr : tr.substr(dot + 1U);
        if (last.empty()) return false;
        bool all_dec = true;
        for (unsigned char ch : last) {
            if (!is_ascii_digit(ch)) {
                all_dec = false;
                break;
            }
        }
        if (all_dec) return true;
        if (last.size() >= 2U && last[0] == '0' && (last[1] == 'x' || last[1] == 'X')) {
            for (size_t j = 2U; j < last.size(); ++j) {
                if (!is_ascii_hex(static_cast<uint8_t>(last[j]))) return false;
            }
            return true;
        }
        return false;
    };
    if (ends_in_num(lower)) {
        return false;
    }
    bool has_non_ascii = false;
    for (unsigned char c : lower) {
        if (c >= 0x80U) {
            has_non_ascii = true;
            break;
        }
    }
    if (has_non_ascii) {
        std::string ascii_domain;
        if (!gravity::url_internal::domain_to_ascii_string(lower, ascii_domain)) {
            return false;
        }
        std::string mapped_ipv4;
        if (try_parse_ipv4(ascii_domain, &mapped_ipv4)) {
            *out_host = std::move(mapped_ipv4);
            return true;
        }
        *out_host = std::move(ascii_domain);
        return true;
    }
    *out_host = std::move(lower);
    return true;
}

bool is_single_dot_seg(std::string_view seg) noexcept {
    return seg == "." || seg == "%2e" || seg == "%2E";
}

bool is_double_dot_seg(std::string_view seg) noexcept {
    return seg == ".." || seg == ".%2e" || seg == "%2e." || seg == "%2e%2e" ||
           seg == ".%2E" || seg == "%2E." || seg == "%2E%2E";
}

void shorten_path(std::vector<std::string>& path, bool is_file_scheme) noexcept {
    if (path.empty()) {
        return;
    }
    if (is_file_scheme && path.size() == 1U &&
        gravity::url_internal::is_windows_drive_letter_segment(path[0]) && path[0][1] == ':') {
        return;
    }
    path.pop_back();
}

std::vector<std::string> normalize_path_segments_ex(const std::vector<std::string>& raw_segs,
                                                    bool is_file_scheme) {
    std::vector<std::string> out;
    for (size_t i = 0U; i < raw_segs.size(); ++i) {
        const std::string& seg = raw_segs[i];
        const bool is_last = (i + 1U == raw_segs.size());
        if (is_double_dot_seg(seg)) {
            shorten_path(out, is_file_scheme);
            if (is_last) {
                out.emplace_back();
            }
            continue;
        }
        if (is_single_dot_seg(seg)) {
            if (is_last) {
                out.emplace_back();
            }
            continue;
        }
        if (is_file_scheme && out.empty() &&
            gravity::url_internal::is_windows_drive_letter_segment(seg)) {
            std::string normalized = seg;
            normalized[1] = ':';
            out.push_back(std::move(normalized));
            continue;
        }
        out.push_back(percent_encode_str(seg, needs_percent_encode_path));
    }
    return out;
}

std::vector<std::string> split_path(std::string_view p) {
    std::vector<std::string> segs;
    if (p.empty()) {
        return segs;
    }
    size_t pos = 0U;
    if (p[0] == '/') {
        pos = 1U;
    }
    while (pos <= p.size()) {
        const size_t slash = p.find('/', pos);
        if (slash == std::string_view::npos) {
            segs.emplace_back(p.substr(pos));
            break;
        }
        segs.emplace_back(p.substr(pos, slash - pos));
        pos = slash + 1U;
    }
    return segs;
}

std::string join_path_ex(const std::vector<std::string>& segs, bool special) {
    if (segs.empty()) {
        return special ? "/" : "";
    }
    std::string out;
    for (const auto& s : segs) {
        out.push_back('/');
        out.append(s);
    }
    return out;
}

bool starts_with_windows_drive(std::string_view sv) noexcept {
    if (sv.size() < 2U) return false;
    if (!is_ascii_alpha(static_cast<uint8_t>(sv[0]))) return false;
    if (sv[1] != ':' && sv[1] != '|') return false;
    if (sv.size() == 2U) return true;
    const char c2 = sv[2];
    return c2 == '/' || c2 == '\\' || c2 == '?' || c2 == '#';
}

bool parse_authority_and_port(std::string_view auth,
                              bool is_file,
                              bool is_special,
                              std::string_view scheme,
                              std::string* out_username,
                              std::string* out_password,
                              std::string* out_host,
                              uint16_t* out_port,
                              bool* out_has_port) {
    bool saw_at = false;
    bool saw_port_colon = false;
    if (!is_file) {
        const size_t at = auth.rfind('@');
        if (at != std::string_view::npos) {
            saw_at = true;
            const std::string_view userinfo = auth.substr(0U, at);
            auth = auth.substr(at + 1U);
            const size_t cpos = userinfo.find(':');
            if (cpos == std::string_view::npos) {
                *out_username = percent_encode_str(userinfo, needs_percent_encode_userinfo);
            } else {
                *out_username = percent_encode_str(userinfo.substr(0U, cpos), needs_percent_encode_userinfo);
                *out_password = percent_encode_str(userinfo.substr(cpos + 1U), needs_percent_encode_userinfo);
            }
        }
    }

    std::string_view raw_host = auth;
    if (!auth.empty() && auth.front() == '[') {
        const size_t rb = auth.find(']');
        if (rb == std::string_view::npos) return false;
        raw_host = auth.substr(0U, rb + 1U);
        if (rb + 1U < auth.size()) {
            if (is_file || auth[rb + 1U] != ':') return false;
            saw_port_colon = true;
            const std::string_view port_sv = auth.substr(rb + 2U);
            if (!port_sv.empty()) {
                uint32_t port_v = 0U;
                for (unsigned char pc : port_sv) {
                    if (!is_ascii_digit(pc)) return false;
                    port_v = port_v * 10U + (pc - '0');
                    if (port_v > static_cast<uint32_t>(GRAVITY_URL_MAX_PORT)) return false;
                }
                if (!is_special || port_v != special_scheme_default_port(scheme)) {
                    *out_port = static_cast<uint16_t>(port_v);
                    *out_has_port = true;
                }
            }
        }
    } else if (!is_file) {
        const size_t pcolon = auth.rfind(':');
        if (pcolon != std::string_view::npos) {
            saw_port_colon = true;
            raw_host = auth.substr(0U, pcolon);
            const std::string_view port_sv = auth.substr(pcolon + 1U);
            if (!port_sv.empty()) {
                uint32_t port_v = 0U;
                for (unsigned char pc : port_sv) {
                    if (!is_ascii_digit(pc)) return false;
                    port_v = port_v * 10U + (pc - '0');
                    if (port_v > static_cast<uint32_t>(GRAVITY_URL_MAX_PORT)) return false;
                }
                if (!is_special || port_v != special_scheme_default_port(scheme)) {
                    *out_port = static_cast<uint16_t>(port_v);
                    *out_has_port = true;
                }
            }
        }
    }

    if (raw_host.empty()) {
        if (is_file) {
            out_host->clear();
            return true;
        }
        if (is_special || saw_at || saw_port_colon || !out_username->empty() ||
            !out_password->empty() || *out_has_port) {
            return false;
        }
        out_host->clear();
        return true;
    }

    if (!normalize_host(raw_host, is_special, out_host)) {
        return false;
    }
    if (is_file && *out_host == "localhost") {
        out_host->clear();
    }
    return true;
}

} /* namespace */

struct GravityUrl {
    const GravityAllocator* allocator = nullptr;
    std::string scheme;
    std::string username;
    std::string password;
    std::string host;
    uint16_t port = GRAVITY_URL_DEFAULT_PORT_NONE;
    std::string host_with_port;
    std::string pathname;
    std::string search;
    std::string hash;
    std::string href;
    bool special = false;
    bool opaque_path = false;
    bool has_host = false;
    bool has_port = false;
    bool has_blob_origin = false;
    std::string blob_origin_scheme;
    std::string blob_origin_host;
    uint16_t blob_origin_port = GRAVITY_URL_DEFAULT_PORT_NONE;
    GravityUrlSearchParams* live_params = nullptr;
};

namespace {

GravityStatus parse_url_internal(const char* input,
                                 size_t len,
                                 const GravityUrl* base,
                                 GravityEncodingId encoding_override,
                                 const GravityAllocator* allocator,
                                 bool resolve_blob_origin,
                                 GravityUrl** out_url);

void rebuild_derived(GravityUrl* u, bool resolve_blob_origin = true) {
    u->host_with_port = u->host;
    if (u->has_port) {
        u->host_with_port.push_back(':');
        u->host_with_port.append(std::to_string(u->port));
    }
    u->href = u->scheme;
    u->href.push_back(':');
    if (u->has_host) {
        u->href.append("//");
        if (!u->username.empty() || !u->password.empty()) {
            u->href.append(u->username);
            if (!u->password.empty()) {
                u->href.push_back(':');
                u->href.append(u->password);
            }
            u->href.push_back('@');
        }
        u->href.append(u->host_with_port);
    } else if (!u->opaque_path && u->pathname.size() >= 2U &&
               u->pathname[0] == '/' && u->pathname[1] == '/') {
        u->href.append("/.");
    }
    u->href.append(u->pathname);
    u->href.append(u->search);
    u->href.append(u->hash);

    u->has_blob_origin = false;
    u->blob_origin_scheme.clear();
    u->blob_origin_host.clear();
    u->blob_origin_port = GRAVITY_URL_DEFAULT_PORT_NONE;
    if (resolve_blob_origin && u->scheme == "blob" && !u->pathname.empty()) {
        GravityUrl* inner = nullptr;
        if (parse_url_internal(u->pathname.data(), u->pathname.size(), nullptr, GRAVITY_ENC_UTF8,
                               u->allocator, false, &inner) == GRAVITY_OK &&
            inner != nullptr) {
            if ((inner->scheme == "http" || inner->scheme == "https") && !inner->opaque_path) {
                u->has_blob_origin = true;
                u->blob_origin_scheme = inner->scheme;
                u->blob_origin_host = inner->host;
                u->blob_origin_port =
                    inner->has_port ? inner->port : special_scheme_default_port(inner->scheme);
            }
            gravity_url_destroy(inner);
        }
    }
}

void sync_live_params(GravityUrl* u) {
    if (u != nullptr && u->live_params != nullptr) {
        gravity::url_internal::url_params_sync_from_query(u->live_params, u->search);
    }
}

bool try_parse_port_prefix(std::string_view sv, uint16_t* out_port) noexcept {
    if (sv.empty() || !is_ascii_digit(static_cast<uint8_t>(sv[0]))) {
        return false;
    }
    uint32_t port_v = 0U;
    for (unsigned char pc : sv) {
        if (!is_ascii_digit(pc)) {
            break; /* WHATWG port state terminates on non-digit under state override */
        }
        port_v = port_v * 10U + (pc - '0');
        if (port_v > static_cast<uint32_t>(GRAVITY_URL_MAX_PORT)) {
            return false;
        }
    }
    *out_port = static_cast<uint16_t>(port_v);
    return true;
}

bool set_host_impl(GravityUrl* url, std::string_view raw, bool allow_port) {
    if (url == nullptr || url->opaque_path) {
        return false;
    }
    const std::string cleaned = strip_tabs_newlines(raw);
    size_t stop = cleaned.size();
    for (size_t i = 0U; i < cleaned.size(); ++i) {
        const char c = cleaned[i];
        if (c == '/' || c == '?' || c == '#' || (url->special && c == '\\')) {
            stop = i;
            break;
        }
    }
    const std::string_view sv(cleaned.data(), stop);
    const bool is_file = (url->scheme == "file");

    if (!allow_port || is_file) {
        bool in_brackets = false;
        for (char c : sv) {
            if (c == '[') in_brackets = true;
            else if (c == ']') in_brackets = false;
            else if (c == ':' && !in_brackets) return false;
        }
        std::string new_host;
        if (sv.empty()) {
            if (url->special && !is_file) return false;
            if (!url->username.empty() || !url->password.empty() || url->has_port) return false;
        } else {
            if (!normalize_host(sv, url->special, &new_host)) return false;
            if (is_file && new_host == "localhost") {
                new_host.clear();
            }
            if (new_host.empty() && !is_file &&
                (!url->username.empty() || !url->password.empty() || url->has_port)) {
                return false;
            }
        }
        url->host = std::move(new_host);
        url->has_host = true;
        return true;
    }

    size_t colon_pos = std::string_view::npos;
    bool in_brackets = false;
    for (size_t i = 0U; i < sv.size(); ++i) {
        if (sv[i] == '[') in_brackets = true;
        else if (sv[i] == ']') in_brackets = false;
        else if (sv[i] == ':' && !in_brackets) {
            colon_pos = i;
            break;
        }
    }
    const std::string_view host_part =
        (colon_pos == std::string_view::npos) ? sv : sv.substr(0U, colon_pos);
    const bool has_port_part = (colon_pos != std::string_view::npos);
    const std::string_view port_part =
        has_port_part ? sv.substr(colon_pos + 1U) : std::string_view{};

    std::string new_host;
    if (host_part.empty()) {
        if (has_port_part) return false;
        if (url->special) return false;
        if (!url->username.empty() || !url->password.empty() || url->has_port) return false;
    } else {
        if (!normalize_host(host_part, url->special, &new_host)) return false;
        if (new_host.empty() &&
            (!url->username.empty() || !url->password.empty() || url->has_port)) {
            return false;
        }
    }
    url->host = std::move(new_host);
    url->has_host = true;

    if (has_port_part && !port_part.empty()) {
        uint16_t pv = 0U;
        if (try_parse_port_prefix(port_part, &pv)) {
            if (url->special && pv == special_scheme_default_port(url->scheme)) {
                url->has_port = false;
                url->port = static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
            } else {
                url->has_port = true;
                url->port = pv;
            }
        }
    }
    return true;
}

GravityStatus parse_url_internal(const char* input,
                                 size_t len,
                                 const GravityUrl* base,
                                 GravityEncodingId encoding_override,
                                 const GravityAllocator* allocator,
                                 bool resolve_blob_origin,
                                 GravityUrl** out_url) {
    if (out_url == nullptr || (input == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_url = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    /* Strip leading/trailing C0 controls & space, and remove inner ASCII tabs/newlines */
    std::string clean;
    clean.reserve(len);
    for (size_t i = 0U; i < len; ++i) {
        const uint8_t c = static_cast<uint8_t>(input[i]);
        if (c == '\t' || c == '\n' || c == '\r') {
            continue;
        }
        clean.push_back(static_cast<char>(c));
    }
    size_t start = 0U;
    while (start < clean.size() && is_c0_or_space(static_cast<uint8_t>(clean[start]))) {
        ++start;
    }
    size_t end = clean.size();
    while (end > start && is_c0_or_space(static_cast<uint8_t>(clean[end - 1U]))) {
        --end;
    }
    std::string_view sv(clean.data() + start, end - start);

    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityUrl), alignof(GravityUrl));
    if (mem == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    auto* u = new (mem) GravityUrl{};
    u->allocator = alloc;

    /* Detect explicit scheme */
    size_t colon = std::string_view::npos;
    if (!sv.empty() && is_ascii_alpha(static_cast<uint8_t>(sv[0]))) {
        for (size_t i = 1U; i < sv.size(); ++i) {
            const uint8_t c = static_cast<uint8_t>(sv[i]);
            if (c == ':') {
                colon = i;
                break;
            }
            if (!is_scheme_char(c)) {
                break;
            }
        }
    }

    std::string_view rest = sv;
    bool has_explicit_scheme = false;
    bool relative_to_base = false;
    if (colon != std::string_view::npos) {
        has_explicit_scheme = true;
        for (size_t i = 0U; i < colon; ++i) {
            u->scheme.push_back(static_cast<char>(to_lower(static_cast<uint8_t>(sv[i]))));
        }
        u->special = is_special_scheme(u->scheme);
        rest = sv.substr(colon + 1U);
    } else {
        if (base == nullptr) {
            gravity_url_destroy(u);
            return GRAVITY_ERR_SYNTAX;
        }
        u->scheme = base->scheme;
        u->special = base->special;
        relative_to_base = true;
    }

    const size_t hash_pos = rest.find('#');
    if (hash_pos != std::string_view::npos) {
        u->hash = "#" + percent_encode_str(rest.substr(hash_pos + 1U), needs_percent_encode_fragment);
        rest = rest.substr(0U, hash_pos);
    }
    const size_t query_pos = rest.find('?');
    bool has_query = false;
    if (query_pos != std::string_view::npos) {
        has_query = true;
        u->search = "?" + percent_encode_query_ex(rest.substr(query_pos + 1U), u->special,
                                                  u->scheme, encoding_override, alloc);
        rest = rest.substr(0U, query_pos);
    }

    if (relative_to_base && base->opaque_path) {
        if (!rest.empty() || has_query) {
            gravity_url_destroy(u);
            return GRAVITY_ERR_SYNTAX;
        }
        u->opaque_path = true;
        u->pathname = base->pathname;
        u->search = base->search;
        rebuild_derived(u);
        *out_url = u;
        return GRAVITY_OK;
    }

    std::string path_norm(rest);
    if (u->special) {
        std::replace(path_norm.begin(), path_norm.end(), '\\', '/');
    }
    std::string_view psv(path_norm);

    size_t leading_slashes = 0U;
    while (leading_slashes < psv.size() && psv[leading_slashes] == '/') {
        ++leading_slashes;
    }

    const bool is_file = (u->scheme == "file");
    if (has_explicit_scheme && u->special && !is_file &&
        base != nullptr && u->scheme == base->scheme && leading_slashes < 2U) {
        relative_to_base = true;
    } else if (has_explicit_scheme && is_file &&
               base != nullptr && base->scheme == "file" &&
               leading_slashes == 0U && !starts_with_windows_drive(psv)) {
        relative_to_base = true;
    }

    if (relative_to_base && base != nullptr && leading_slashes == 0U && psv.empty()) {
        u->username = base->username;
        u->password = base->password;
        u->host = base->host;
        u->port = base->port;
        u->has_host = base->has_host;
        u->has_port = base->has_port;
        u->pathname = base->pathname;
        if (!has_query) {
            u->search = base->search;
        }
        rebuild_derived(u);
        *out_url = u;
        return GRAVITY_OK;
    }

    if (is_file && (!relative_to_base || leading_slashes >= 2U)) {
        u->has_host = true;
        if (leading_slashes >= 2U) {
            psv.remove_prefix(2U);
            if (!psv.empty() && psv.front() == '/') {
                std::vector<std::string> raw_segs = split_path(psv);
                u->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, true), true);
            } else {
                const size_t slash = psv.find('/');
                const std::string_view auth = slash == std::string_view::npos ? psv : psv.substr(0U, slash);
                const std::string_view tail = slash == std::string_view::npos ? std::string_view{} : psv.substr(slash);
                if (gravity::url_internal::is_windows_drive_letter_segment(auth)) {
                    std::vector<std::string> raw_segs = split_path(psv);
                    u->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, true), true);
                } else {
                    if (!parse_authority_and_port(auth, true, true, u->scheme,
                                                  &u->username, &u->password, &u->host,
                                                  &u->port, &u->has_port)) {
                        gravity_url_destroy(u);
                        return GRAVITY_ERR_SYNTAX;
                    }
                    std::vector<std::string> raw_segs = split_path(tail);
                    u->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, true), true);
                }
            }
        } else {
            /* file:/... or file:C:/... or file:a/b */
            if (leading_slashes == 1U && base != nullptr && base->scheme == "file" &&
                !base->host.empty()) {
                std::vector<std::string> p_segs = split_path(psv);
                if (!p_segs.empty() && gravity::url_internal::is_windows_drive_letter_segment(p_segs[0])) {
                    u->host = base->host;
                }
            } else if (leading_slashes == 0U && base != nullptr && base->scheme == "file" &&
                       !base->host.empty() && starts_with_windows_drive(psv)) {
                u->host = base->host;
            }
            std::vector<std::string> raw_segs = split_path(psv);
            u->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, true), true);
        }
    } else if ((u->special && !is_file && (!relative_to_base || leading_slashes >= 2U)) ||
               (!u->special && leading_slashes >= 2U)) {
        u->has_host = true;
        if (u->special) {
            while (!psv.empty() && psv.front() == '/') {
                psv.remove_prefix(1U);
            }
        } else {
            psv.remove_prefix(2U);
        }
        const size_t slash = psv.find('/');
        const std::string_view auth = slash == std::string_view::npos ? psv : psv.substr(0U, slash);
        const std::string_view tail = slash == std::string_view::npos ? std::string_view{} : psv.substr(slash);
        if (!parse_authority_and_port(auth, false, u->special, u->scheme,
                                      &u->username, &u->password, &u->host,
                                      &u->port, &u->has_port)) {
            gravity_url_destroy(u);
            return GRAVITY_ERR_SYNTAX;
        }
        std::vector<std::string> raw_segs = split_path(tail);
        u->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, false), u->special);
    } else if (!u->special && !relative_to_base) {
        if (psv.starts_with("/")) {
            u->opaque_path = false;
            u->has_host = false;
            u->pathname = join_path_ex(normalize_path_segments_ex(split_path(psv), false), false);
        } else {
            u->opaque_path = true;
            u->has_host = false;
            std::string enc_opaque =
                percent_encode_str(psv, [](uint8_t c) { return c <= 0x1FU || c >= 0x7FU; });
            if ((has_query || !u->hash.empty()) && !enc_opaque.empty() && enc_opaque.back() == ' ') {
                enc_opaque.pop_back();
                enc_opaque.append("%20");
            }
            u->pathname = std::move(enc_opaque);
        }
    } else if (relative_to_base && is_file && starts_with_windows_drive(psv)) {
        u->username.clear();
        u->password.clear();
        u->host = (base != nullptr && base->scheme == "file") ? base->host : std::string{};
        u->port = GRAVITY_URL_DEFAULT_PORT_NONE;
        u->has_host = true;
        u->has_port = false;
        u->pathname = join_path_ex(normalize_path_segments_ex(split_path(psv), true), true);
    } else {
        /* Relative to base (including special same-scheme single slash or path) */
        if (base != nullptr) {
            u->username = base->username;
            u->password = base->password;
            u->host = base->host;
            u->port = base->port;
            u->has_host = base->has_host;
            u->has_port = base->has_port;
        }
        std::vector<std::string> raw_segs;
        if (psv.starts_with("/")) {
            if (is_file && base != nullptr && !base->pathname.empty()) {
                std::vector<std::string> base_segs = split_path(base->pathname);
                if (!base_segs.empty() &&
                    gravity::url_internal::is_windows_drive_letter_segment(base_segs[0])) {
                    std::vector<std::string> p_segs = split_path(psv);
                    if (p_segs.empty() || !gravity::url_internal::is_windows_drive_letter_segment(p_segs[0])) {
                        raw_segs.push_back(base_segs[0]);
                    }
                    for (const auto& s : p_segs) {
                        raw_segs.push_back(s);
                    }
                } else {
                    raw_segs = split_path(psv);
                }
            } else {
                raw_segs = split_path(psv);
            }
        } else if (base != nullptr) {
            raw_segs = split_path(base->pathname);
            if (!raw_segs.empty()) {
                raw_segs.pop_back();
            }
            for (const auto& s : split_path(psv)) {
                raw_segs.push_back(s);
            }
        } else {
            raw_segs = split_path(psv);
        }
        u->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, is_file), u->special || !raw_segs.empty());
    }

    rebuild_derived(u, resolve_blob_origin);
    *out_url = u;
    return GRAVITY_OK;
}

} /* namespace */

namespace gravity::url_internal {

std::string url_get_query_string(const GravityUrl* url) {
    if (url == nullptr || url->search.size() <= 1U) {
        return {};
    }
    return url->search.substr(1U);
}

void url_apply_search_params_string(GravityUrl* url, std::string_view serialized_query) {
    if (url == nullptr) {
        return;
    }
    if (serialized_query.empty()) {
        url->search.clear();
    } else {
        url->search = "?" + std::string(serialized_query);
    }
    rebuild_derived(url);
}

} /* namespace gravity::url_internal */

extern "C" {

GravityStatus gravity_url_parse_with_encoding(const char* input,
                                              size_t len,
                                              const GravityUrl* base,
                                              GravityEncodingId encoding_override,
                                              const GravityAllocator* allocator,
                                              GravityUrl** out_url) {
    return parse_url_internal(input, len, base, encoding_override, allocator, true, out_url);
}

GravityStatus gravity_url_parse(const char* input,
                                size_t len,
                                const GravityUrl* base,
                                const GravityAllocator* allocator,
                                GravityUrl** out_url) {
    return parse_url_internal(input, len, base, GRAVITY_ENC_UTF8, allocator, true, out_url);
}

bool gravity_url_can_parse(const char* input, size_t len, const GravityUrl* base) {
    if (input == nullptr && len > 0U) {
        return false;
    }
    GravityUrl* tmp = nullptr;
    const GravityStatus st = gravity_url_parse(input != nullptr ? input : "", len, base, nullptr, &tmp);
    gravity_url_destroy(tmp);
    return st == GRAVITY_OK;
}

void gravity_url_destroy(GravityUrl* url) {
    if (url == nullptr) {
        return;
    }
    if (url->live_params != nullptr) {
        gravity::url_internal::url_params_destroy_owned(url->live_params);
        url->live_params = nullptr;
    }
    const GravityAllocator* alloc = url->allocator;
    url->~GravityUrl();
    gravity_free_aligned(alloc, url, sizeof(GravityUrl), alignof(GravityUrl));
}

GravityStatus gravity_url_set_href(GravityUrl* url, const char* href, size_t len) {
    if (url == nullptr || (href == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityUrl* parsed = nullptr;
    const GravityStatus st = gravity_url_parse(href != nullptr ? href : "", len, nullptr,
                                               url->allocator, &parsed);
    if (st != GRAVITY_OK || parsed == nullptr) {
        return st != GRAVITY_OK ? st : GRAVITY_ERR_SYNTAX;
    }
    url->scheme = std::move(parsed->scheme);
    url->username = std::move(parsed->username);
    url->password = std::move(parsed->password);
    url->host = std::move(parsed->host);
    url->port = parsed->port;
    url->host_with_port = std::move(parsed->host_with_port);
    url->pathname = std::move(parsed->pathname);
    url->search = std::move(parsed->search);
    url->hash = std::move(parsed->hash);
    url->href = std::move(parsed->href);
    url->special = parsed->special;
    url->opaque_path = parsed->opaque_path;
    url->has_host = parsed->has_host;
    url->has_port = parsed->has_port;
    url->has_blob_origin = parsed->has_blob_origin;
    url->blob_origin_scheme = std::move(parsed->blob_origin_scheme);
    url->blob_origin_host = std::move(parsed->blob_origin_host);
    url->blob_origin_port = parsed->blob_origin_port;
    gravity_url_destroy(parsed);
    sync_live_params(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_protocol(GravityUrl* url, const char* protocol, size_t len) {
    if (url == nullptr || (protocol == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const std::string cleaned = strip_tabs_newlines(
        std::string_view(protocol != nullptr ? protocol : "", len));
    if (cleaned.empty() || !is_ascii_alpha(static_cast<uint8_t>(cleaned[0]))) {
        return GRAVITY_ERR_SYNTAX;
    }
    std::string new_scheme;
    new_scheme.reserve(cleaned.size());
    new_scheme.push_back(static_cast<char>(to_lower(static_cast<uint8_t>(cleaned[0]))));
    for (size_t i = 1U; i < cleaned.size(); ++i) {
        const uint8_t c = static_cast<uint8_t>(cleaned[i]);
        if (c == ':') {
            break;
        }
        if (!is_scheme_char(c)) {
            return GRAVITY_ERR_SYNTAX;
        }
        new_scheme.push_back(static_cast<char>(to_lower(c)));
    }
    const bool new_special = is_special_scheme(new_scheme);
    if (new_special != url->special) {
        return GRAVITY_ERR_SYNTAX;
    }
    if ((new_scheme == "file") != (url->scheme == "file")) {
        if (new_scheme == "file") {
            if (!url->username.empty() || !url->password.empty() || url->has_port ||
                url->opaque_path) {
                return GRAVITY_ERR_SYNTAX;
            }
        } else {
            if (url->host.empty()) {
                return GRAVITY_ERR_SYNTAX;
            }
        }
    }
    url->scheme = std::move(new_scheme);
    url->special = new_special;
    if (url->scheme == "file" && url->host == "localhost") {
        url->host.clear();
    }
    if (url->has_port && url->special &&
        url->port == special_scheme_default_port(url->scheme)) {
        url->has_port = false;
        url->port = static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
    }
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_username(GravityUrl* url, const char* username, size_t len) {
    if (url == nullptr || (username == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!url->has_host || url->host.empty() || url->scheme == "file") {
        return GRAVITY_ERR_SYNTAX;
    }
    url->username = percent_encode_str(
        std::string_view(username != nullptr ? username : "", len),
        needs_percent_encode_userinfo);
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_password(GravityUrl* url, const char* password, size_t len) {
    if (url == nullptr || (password == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!url->has_host || url->host.empty() || url->scheme == "file") {
        return GRAVITY_ERR_SYNTAX;
    }
    url->password = percent_encode_str(
        std::string_view(password != nullptr ? password : "", len),
        needs_percent_encode_userinfo);
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_host(GravityUrl* url, const char* host, size_t len) {
    if (url == nullptr || (host == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!set_host_impl(url, std::string_view(host != nullptr ? host : "", len), true)) {
        return GRAVITY_ERR_SYNTAX;
    }
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_hostname(GravityUrl* url, const char* hostname, size_t len) {
    if (url == nullptr || (hostname == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!set_host_impl(url, std::string_view(hostname != nullptr ? hostname : "", len), false)) {
        return GRAVITY_ERR_SYNTAX;
    }
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_port(GravityUrl* url, const char* port, size_t len) {
    if (url == nullptr || (port == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!url->has_host || url->host.empty() || url->scheme == "file") {
        return GRAVITY_ERR_SYNTAX;
    }
    if (len == 0U) {
        url->has_port = false;
        url->port = static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
        rebuild_derived(url);
        return GRAVITY_OK;
    }
    const std::string cleaned = strip_tabs_newlines(std::string_view(port, len));
    if (cleaned.empty()) {
        return GRAVITY_OK; /* WHATWG port state: EOF with empty buffer does not clear port */
    }
    uint16_t pv = 0U;
    if (!try_parse_port_prefix(cleaned, &pv)) {
        return GRAVITY_ERR_SYNTAX;
    }
    if (url->special && pv == special_scheme_default_port(url->scheme)) {
        url->has_port = false;
        url->port = static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
    } else {
        url->has_port = true;
        url->port = pv;
    }
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_pathname(GravityUrl* url, const char* path, size_t len) {
    if (url == nullptr || url->opaque_path || (path == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::string norm = strip_tabs_newlines(std::string_view(path != nullptr ? path : "", len));
    if (url->special) {
        std::replace(norm.begin(), norm.end(), '\\', '/');
    }
    if (norm.empty()) {
        url->pathname = (url->special || !url->has_host) ? "/" : "";
    } else {
        const std::vector<std::string> raw_segs = split_path(norm);
        const bool is_file = (url->scheme == "file");
        url->pathname = join_path_ex(normalize_path_segments_ex(raw_segs, is_file),
                                     url->special || !url->has_host || !raw_segs.empty());
    }
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_search(GravityUrl* url, const char* search, size_t len) {
    if (url == nullptr || (search == nullptr && len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    const std::string cleaned =
        strip_tabs_newlines(std::string_view(search != nullptr ? search : "", len));
    std::string_view sv(cleaned);
    if (sv.empty()) {
        url->search.clear();
    } else {
        if (sv.front() == '?') sv.remove_prefix(1U);
        url->search = "?" + percent_encode_query_str(sv, url->special);
    }
    sync_live_params(url);
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityStatus gravity_url_set_hash(GravityUrl* url, const char* hash, size_t len) {
    if (url == nullptr || (hash == nullptr && len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    const std::string cleaned =
        strip_tabs_newlines(std::string_view(hash != nullptr ? hash : "", len));
    std::string_view sv(cleaned);
    if (sv.empty()) {
        url->hash.clear();
    } else {
        if (sv.front() == '#') sv.remove_prefix(1U);
        url->hash = "#" + percent_encode_str(sv, needs_percent_encode_fragment);
    }
    rebuild_derived(url);
    return GRAVITY_OK;
}

GravityUrlSearchParams* gravity_url_search_params(GravityUrl* url) {
    if (url == nullptr) {
        return nullptr;
    }
    if (url->live_params == nullptr) {
        url->live_params = gravity::url_internal::url_params_create_linked(url, url->allocator);
    }
    return url->live_params;
}

GravityStrSpan gravity_url_href(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->href.data(), url->href.size()} : GravityStrSpan{};
}
GravityStrSpan gravity_url_scheme(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->scheme.data(), url->scheme.size()} : GravityStrSpan{};
}
GravityStrSpan gravity_url_username(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->username.data(), url->username.size()} : GravityStrSpan{};
}
GravityStrSpan gravity_url_password(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->password.data(), url->password.size()} : GravityStrSpan{};
}
GravityStrSpan gravity_url_host(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->host_with_port.data(), url->host_with_port.size()} : GravityStrSpan{};
}
GravityStrSpan gravity_url_hostname(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->host.data(), url->host.size()} : GravityStrSpan{};
}
uint16_t gravity_url_port(const GravityUrl* url) {
    return url != nullptr ? url->port : static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
}
bool gravity_url_has_port(const GravityUrl* url) {
    return url != nullptr ? url->has_port : false;
}
GravityStrSpan gravity_url_pathname(const GravityUrl* url) {
    return url != nullptr ? GravityStrSpan{url->pathname.data(), url->pathname.size()} : GravityStrSpan{};
}
GravityStrSpan gravity_url_search(const GravityUrl* url) {
    if (url == nullptr || url->search.size() <= 1U) {
        return GravityStrSpan{};
    }
    return GravityStrSpan{url->search.data(), url->search.size()};
}
GravityStrSpan gravity_url_hash(const GravityUrl* url) {
    if (url == nullptr || url->hash.size() <= 1U) {
        return GravityStrSpan{};
    }
    return GravityStrSpan{url->hash.data(), url->hash.size()};
}
bool gravity_url_is_special(const GravityUrl* url) {
    return url != nullptr ? url->special : false;
}
bool gravity_url_has_opaque_path(const GravityUrl* url) {
    return url != nullptr ? url->opaque_path : false;
}

GravityOrigin gravity_url_origin(const GravityUrl* url) {
    GravityOrigin orig{};
    if (url == nullptr) {
        orig.is_opaque = true;
        return orig;
    }
    if (url->scheme == "blob") {
        if (!url->has_blob_origin) {
            orig.is_opaque = true;
            return orig;
        }
        orig.is_opaque = false;
        orig.scheme = GravityStrSpan{url->blob_origin_scheme.data(), url->blob_origin_scheme.size()};
        orig.host = GravityStrSpan{url->blob_origin_host.data(), url->blob_origin_host.size()};
        orig.port = url->blob_origin_port;
        return orig;
    }
    if (url->opaque_path || !url->special || url->scheme == "file") {
        orig.is_opaque = true;
        return orig;
    }
    orig.is_opaque = false;
    orig.scheme = GravityStrSpan{url->scheme.data(), url->scheme.size()};
    orig.host = GravityStrSpan{url->host.data(), url->host.size()};
    orig.port = url->has_port ? url->port : special_scheme_default_port(url->scheme);
    return orig;
}

bool gravity_origin_same(const GravityOrigin* a, const GravityOrigin* b) {
    if (a == nullptr || b == nullptr || a->is_opaque || b->is_opaque) {
        return false;
    }
    return a->port == b->port &&
           gravity_str_eq(a->scheme, b->scheme) &&
           gravity_str_eq(a->host, b->host);
}

} /* extern "C" */
