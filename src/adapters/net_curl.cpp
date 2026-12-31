#include "gravity/adapters/net_curl.h"
#include "gravity/core/spec_constants.h"
#include "gravity/url/url.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <list>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
#include <curl/curl.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <windns.h>
#include <winhttp.h>
#endif

namespace {

using SteadyClock = std::chrono::steady_clock;

constexpr char kDefaultUserAgent[] = "GravityEngine/0.1";
constexpr size_t kMaxHttpCacheTotalBytes = 64U * 1024U * 1024U;
constexpr int64_t kMsPerSecond = 1000LL;
constexpr uint16_t kHttpStatusNotModified = 304U;
constexpr uint16_t kHttpStatusOkMin = 200U;
constexpr uint16_t kHttpStatusRedirectMin = 300U;
constexpr uint16_t kHttpStatusClientErrorMin = 400U;
constexpr uint32_t kDefaultMaxAgeFallbackSec = 0U;
constexpr int kAsciiUpperToLowerDelta = 'a' - 'A';
constexpr int kDecimalBase = 10;
constexpr int64_t kMaxFreshnessSec = static_cast<int64_t>(INT32_MAX);
constexpr size_t kMaxCacheVariantsPerUrl = 8U;

#if !defined(GRAVITY_NET_CURL_USE_LIBCURL) && defined(_WIN32)
constexpr size_t kReadChunkBytes = 16384U;
constexpr int kMaxGetRetryAttempts = 2;
constexpr size_t kMaxHttp2FallbackHosts = 256U;
constexpr size_t kMaxWinHttpDnsCacheEntries = 256U;
constexpr int64_t kWinHttpDnsCacheTtlSec = 60LL;
constexpr uint16_t kWinSockVersion2_2 = 0x0202U;
constexpr size_t kMaxOsIpv4DnsServers = 4U;
constexpr uint32_t kIpv4OctetMask = 0xFFU;
constexpr uint32_t kIpv4OctetBits = 8U;
constexpr uint32_t kIpv4MaxOctetVal = 255U;
#endif

struct StoredHdr {
    std::string name;
    std::string value;
};

struct OwnedResponseCtx {
    const GravityAllocator* allocator = nullptr;
    std::vector<StoredHdr> headers;
    GravityHttpHeaderView* header_views = nullptr;
    uint8_t* body = nullptr;
    size_t body_len = 0U;
};

void release_curl_response(GravityTransportResponse* resp, void* user_ctx) {
    auto* ctx = static_cast<OwnedResponseCtx*>(user_ctx);
    if (resp != nullptr) {
        resp->headers = nullptr;
        resp->header_count = 0U;
        resp->body = nullptr;
        resp->body_len = 0U;
    }
    if (ctx == nullptr) {
        return;
    }
    const GravityAllocator* alloc =
        ctx->allocator != nullptr ? ctx->allocator : gravity_default_allocator();
    if (ctx->header_views != nullptr) {
        gravity_free_aligned(alloc, ctx->header_views,
                             ctx->headers.size() * sizeof(GravityHttpHeaderView),
                             alignof(GravityHttpHeaderView));
    }
    if (ctx->body != nullptr) {
        gravity_free_aligned(alloc, ctx->body, ctx->body_len, alignof(uint8_t));
    }
    ctx->~OwnedResponseCtx();
    gravity_free_aligned(alloc, ctx, sizeof(OwnedResponseCtx), alignof(OwnedResponseCtx));
}

GravityStatus finalize_response(const GravityAllocator* alloc,
                                uint16_t status_code,
                                std::vector<StoredHdr>&& hdrs,
                                const std::vector<uint8_t>& body_vec,
                                GravityTransportResponse* out_resp) {
    void* ctx_mem =
        gravity_alloc_aligned(alloc, sizeof(OwnedResponseCtx), alignof(OwnedResponseCtx));
    if (ctx_mem == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    auto* ctx = new (ctx_mem) OwnedResponseCtx{};
    ctx->allocator = alloc;
    ctx->headers = std::move(hdrs);

    if (!ctx->headers.empty()) {
        ctx->header_views = static_cast<GravityHttpHeaderView*>(
            gravity_alloc_aligned(alloc, ctx->headers.size() * sizeof(GravityHttpHeaderView),
                                  alignof(GravityHttpHeaderView)));
        if (ctx->header_views == nullptr) {
            release_curl_response(nullptr, ctx);
            return GRAVITY_ERR_OOM;
        }
        for (size_t i = 0U; i < ctx->headers.size(); ++i) {
            ctx->header_views[i].name =
                GravityStrSpan{ctx->headers[i].name.data(), ctx->headers[i].name.size()};
            ctx->header_views[i].value =
                GravityStrSpan{ctx->headers[i].value.data(), ctx->headers[i].value.size()};
        }
    }

    if (!body_vec.empty()) {
        ctx->body_len = body_vec.size();
        ctx->body = static_cast<uint8_t*>(
            gravity_alloc_aligned(alloc, ctx->body_len, alignof(uint8_t)));
        if (ctx->body == nullptr) {
            release_curl_response(nullptr, ctx);
            return GRAVITY_ERR_OOM;
        }
        std::memcpy(ctx->body, body_vec.data(), ctx->body_len);
    }

    out_resp->status_code = status_code;
    out_resp->headers = ctx->header_views;
    out_resp->header_count = ctx->headers.size();
    out_resp->body = ctx->body;
    out_resp->body_len = ctx->body_len;
    out_resp->release = &release_curl_response;
    out_resp->release_ctx = ctx;
    return GRAVITY_OK;
}

const char* method_str(GravityHttpMethod m) noexcept {
    switch (m) {
        case GRAVITY_HTTP_GET: return "GET";
        case GRAVITY_HTTP_HEAD: return "HEAD";
        case GRAVITY_HTTP_POST: return "POST";
        case GRAVITY_HTTP_PUT: return "PUT";
        case GRAVITY_HTTP_DELETE: return "DELETE";
        case GRAVITY_HTTP_OPTIONS: return "OPTIONS";
        case GRAVITY_HTTP_PATCH: return "PATCH";
    }
    return "GET";
}

bool is_unsafe_http_method(GravityHttpMethod m) noexcept {
    return m == GRAVITY_HTTP_POST || m == GRAVITY_HTTP_PUT ||
           m == GRAVITY_HTTP_DELETE || m == GRAVITY_HTTP_PATCH;
}

std::string_view trim_ows(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' ||
                           sv.front() == '\n')) {
        sv.remove_prefix(1U);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' ||
                           sv.back() == '\n')) {
        sv.remove_suffix(1U);
    }
    return sv;
}

bool ascii_eq_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0U; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca + kAsciiUpperToLowerDelta);
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + kAsciiUpperToLowerDelta);
        if (ca != cb) return false;
    }
    return true;
}

std::string ascii_lower(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + kAsciiUpperToLowerDelta);
    }
    return out;
}

/* RFC 9111 §5.2 & RFC 5861 §3: Parse Cache-Control directives (quote-aware, multi-header). */
struct ParsedCacheControl {
    bool present = false;
    bool no_store = false;
    bool no_cache = false;
    bool must_revalidate = false;
    bool immutable = false;
    bool is_private = false;
    bool is_public = false;
    bool has_max_age = false;
    uint32_t max_age_sec = kDefaultMaxAgeFallbackSec;
    bool has_swr = false;
    uint32_t swr_sec = 0U;
    bool has_min_fresh = false;
    uint32_t min_fresh_sec = 0U;
};

bool parse_u32_clamped(std::string_view val, uint32_t& out) noexcept {
    if (val.empty()) return false;
    constexpr uint64_t kMaxClamped = static_cast<uint64_t>(kMaxFreshnessSec);
    uint64_t acc = 0ULL;
    for (char ch : val) {
        if (ch < '0' || ch > '9') return false;
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (acc < kMaxClamped) {
            if (acc > (kMaxClamped - digit) / static_cast<uint64_t>(kDecimalBase)) {
                acc = kMaxClamped;
            } else {
                acc = acc * static_cast<uint64_t>(kDecimalBase) + digit;
            }
        }
    }
    out = static_cast<uint32_t>(acc);
    return true;
}

void merge_cache_control_line(std::string_view raw, ParsedCacheControl& cc) noexcept {
    cc.present = true;
    size_t pos = 0U;
    while (pos < raw.size()) {
        while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == ',')) {
            ++pos;
        }
        if (pos >= raw.size()) break;
        const size_t start = pos;
        bool in_quote = false;
        bool escaped = false;
        while (pos < raw.size()) {
            const char c = raw[pos];
            if (escaped) {
                escaped = false;
            } else if (c == '\\' && in_quote) {
                escaped = true;
            } else if (c == '"') {
                in_quote = !in_quote;
            } else if (c == ',' && !in_quote) {
                break;
            }
            ++pos;
        }
        const std::string_view tok = trim_ows(raw.substr(start, pos - start));
        if (pos < raw.size() && raw[pos] == ',') ++pos;
        if (tok.empty()) continue;

        const size_t eq = tok.find('=');
        const std::string_view name = trim_ows(eq == std::string_view::npos ? tok : tok.substr(0U, eq));
        std::string_view val = (eq == std::string_view::npos) ? std::string_view{} : trim_ows(tok.substr(eq + 1U));
        if (val.size() >= 2U && val.front() == '"' && val.back() == '"') {
            val = val.substr(1U, val.size() - 2U);
        }

        if (ascii_eq_ci(name, "no-store")) {
            cc.no_store = true;
        } else if (ascii_eq_ci(name, "no-cache")) {
            cc.no_cache = true;
        } else if (ascii_eq_ci(name, "must-revalidate")) {
            cc.must_revalidate = true;
        } else if (ascii_eq_ci(name, "immutable")) {
            cc.immutable = true;
        } else if (ascii_eq_ci(name, "private")) {
            cc.is_private = true;
        } else if (ascii_eq_ci(name, "public")) {
            cc.is_public = true;
        } else if (ascii_eq_ci(name, "max-age")) {
            /* RFC 9111 §5.2.2.10: private browser caches honor max-age and ignore s-maxage. */
            uint32_t clamped = 0U;
            if (parse_u32_clamped(val, clamped)) {
                cc.has_max_age = true;
                cc.max_age_sec = clamped;
            }
        } else if (ascii_eq_ci(name, "stale-while-revalidate")) {
            uint32_t clamped = 0U;
            if (parse_u32_clamped(val, clamped)) {
                cc.has_swr = true;
                cc.swr_sec = clamped;
            }
        } else if (ascii_eq_ci(name, "min-fresh")) {
            uint32_t clamped = 0U;
            if (parse_u32_clamped(val, clamped)) {
                cc.has_min_fresh = true;
                cc.min_fresh_sec = clamped;
            }
        }
    }
}

ParsedCacheControl parse_all_response_cache_control(const std::vector<StoredHdr>& hdrs) noexcept {
    ParsedCacheControl cc{};
    for (const StoredHdr& h : hdrs) {
        if (ascii_eq_ci(h.name, "Cache-Control")) {
            merge_cache_control_line(h.value, cc);
        }
    }
    return cc;
}

ParsedCacheControl parse_all_request_cache_control(const GravityTransportRequest* req) noexcept {
    ParsedCacheControl cc{};
    if (req == nullptr || req->headers == nullptr) return cc;
    for (size_t i = 0U; i < req->header_count; ++i) {
        const std::string_view hn(
            req->headers[i].name.data != nullptr ? req->headers[i].name.data : "",
            req->headers[i].name.length);
        if (ascii_eq_ci(hn, "Cache-Control") && req->headers[i].value.data != nullptr) {
            merge_cache_control_line(
                std::string_view(req->headers[i].value.data, req->headers[i].value.length), cc);
        }
    }
    return cc;
}

std::string normalize_ows_value(std::string_view raw) {
    const std::string_view trimmed = trim_ows(raw);
    std::string out;
    out.reserve(trimmed.size());
    bool in_ws = false;
    for (char c : trimmed) {
        if (c == ' ' || c == '\t') {
            if (!in_ws) {
                out.push_back(' ');
                in_ws = true;
            }
        } else {
            out.push_back(c);
            in_ws = false;
        }
    }
    return out;
}

/* RFC 9110 §5.6.7: Parse IMF-fixdate ("Sun, 06 Nov 1994 08:49:37 GMT") to epoch seconds. */
bool parse_imf_fixdate(std::string_view raw, int64_t& out_epoch_sec) noexcept {
    static constexpr std::array<std::string_view, 12U> kMonths = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    raw = trim_ows(raw);
    const size_t comma = raw.find(',');
    if (comma != std::string_view::npos) {
        raw = trim_ows(raw.substr(comma + 1U));
    }
    auto next_tok = [](std::string_view& sv) noexcept -> std::string_view {
        sv = trim_ows(sv);
        size_t i = 0U;
        while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t') ++i;
        const std::string_view t = sv.substr(0U, i);
        sv.remove_prefix(i);
        return t;
    };
    auto parse_int = [](std::string_view sv, int& out) noexcept -> bool {
        constexpr size_t kMaxDateFieldDigits = 4U;
        if (sv.empty() || sv.size() > kMaxDateFieldDigits) return false;
        int acc = 0;
        for (char c : sv) {
            if (c < '0' || c > '9') return false;
            acc = acc * kDecimalBase + (c - '0');
        }
        out = acc;
        return true;
    };
    std::string_view cur = raw;
    const std::string_view day_s = next_tok(cur);
    const std::string_view mon_s = next_tok(cur);
    const std::string_view year_s = next_tok(cur);
    const std::string_view time_s = next_tok(cur);
    int day = 0, year = 0;
    if (!parse_int(day_s, day) || !parse_int(year_s, year)) return false;
    int mon = -1;
    for (size_t i = 0U; i < kMonths.size(); ++i) {
        if (ascii_eq_ci(mon_s, kMonths[i])) {
            mon = static_cast<int>(i) + 1;
            break;
        }
    }
    constexpr int kMaxMonthDay = 31;
    constexpr int kUnixEpochYear = 1970;
    constexpr size_t kImfTimeStrLen = 8U;
    constexpr int kMaxHour = 23;
    constexpr int kMaxMinute = 59;
    constexpr int kMaxSecond = 60;
    if (mon < 1 || day < 1 || day > kMaxMonthDay || year < kUnixEpochYear ||
        time_s.size() != kImfTimeStrLen || time_s[2] != ':' || time_s[5] != ':') {
        return false;
    }
    int hh = 0, mm = 0, ss = 0;
    if (!parse_int(time_s.substr(0U, 2U), hh) ||
        !parse_int(time_s.substr(3U, 2U), mm) ||
        !parse_int(time_s.substr(6U, 2U), ss) ||
        hh > kMaxHour || mm > kMaxMinute || ss > kMaxSecond) {
        return false;
    }
    /* Howard Hinnant civil-from-days / days-from-civil formula (exact Gregorian epoch days). */
    constexpr int64_t kYearsPerEra = 400LL;
    constexpr int64_t kDaysPerEra = 146097LL;
    constexpr int64_t kUnixEpochDaysOffset = 719468LL;
    constexpr uint64_t kDaysPerCommonYear = 365ULL;
    constexpr uint64_t kYearsPerCentury = 100ULL;
    constexpr uint64_t kMonthDayScale = 153ULL;
    const int64_t y_adj = static_cast<int64_t>(year) - (mon <= 2 ? 1LL : 0LL);
    const int64_t era = (y_adj >= 0 ? y_adj : y_adj - (kYearsPerEra - 1LL)) / kYearsPerEra;
    const uint64_t yoe = static_cast<uint64_t>(y_adj - era * kYearsPerEra);
    const uint64_t m_adj = static_cast<uint64_t>(mon + (mon > 2 ? -3 : 9));
    const uint64_t doy = (kMonthDayScale * m_adj + 2ULL) / 5ULL + static_cast<uint64_t>(day) - 1ULL;
    const uint64_t doe = yoe * kDaysPerCommonYear + yoe / 4ULL - yoe / kYearsPerCentury + doy;
    const int64_t days = era * kDaysPerEra + static_cast<int64_t>(doe) - kUnixEpochDaysOffset;
    constexpr int64_t kSecPerDay = 86400LL;
    constexpr int64_t kSecPerHour = 3600LL;
    constexpr int64_t kSecPerMin = 60LL;
    out_epoch_sec = days * kSecPerDay + hh * kSecPerHour + mm * kSecPerMin + ss;
    return true;
}

const StoredHdr* find_stored_header(const std::vector<StoredHdr>& hdrs,
                                    std::string_view name) noexcept {
    for (const StoredHdr& h : hdrs) {
        if (ascii_eq_ci(h.name, name)) return &h;
    }
    return nullptr;
}

bool request_has_header(const GravityTransportRequest* req, std::string_view name) noexcept {
    if (req == nullptr || req->headers == nullptr) return false;
    for (size_t i = 0U; i < req->header_count; ++i) {
        const std::string_view hn(
            req->headers[i].name.data != nullptr ? req->headers[i].name.data : "",
            req->headers[i].name.length);
        if (ascii_eq_ci(hn, name)) return true;
    }
    return false;
}

std::string find_request_header_value(const GravityTransportRequest* req,
                                      std::string_view name) {
    if (req == nullptr || req->headers == nullptr) return {};
    std::string combined;
    bool any = false;
    for (size_t i = 0U; i < req->header_count; ++i) {
        const std::string_view hn(
            req->headers[i].name.data != nullptr ? req->headers[i].name.data : "",
            req->headers[i].name.length);
        if (ascii_eq_ci(hn, name)) {
            if (any) combined.append(", ");
            if (req->headers[i].value.data != nullptr) {
                combined.append(normalize_ows_value(
                    std::string_view(req->headers[i].value.data, req->headers[i].value.length)));
            }
            any = true;
        }
    }
    return combined;
}

bool request_has_pragma_no_cache(const GravityTransportRequest* req) noexcept {
    if (req == nullptr || req->headers == nullptr) return false;
    for (size_t i = 0U; i < req->header_count; ++i) {
        const std::string_view hn(
            req->headers[i].name.data != nullptr ? req->headers[i].name.data : "",
            req->headers[i].name.length);
        if (!ascii_eq_ci(hn, "Pragma") || req->headers[i].value.data == nullptr) continue;
        const std::string_view v(req->headers[i].value.data, req->headers[i].value.length);
        size_t pos = 0U;
        while (pos < v.size()) {
            const size_t comma = v.find(',', pos);
            const std::string_view tok = trim_ows(
                comma == std::string_view::npos ? v.substr(pos) : v.substr(pos, comma - pos));
            if (ascii_eq_ci(tok, "no-cache")) return true;
            if (comma == std::string_view::npos) break;
            pos = comma + 1U;
        }
    }
    return false;
}

struct TransportCacheEntry {
    std::string url_key;
    std::string slot_key;
    uint16_t status_code = 0U;
    std::vector<StoredHdr> headers;
    std::vector<uint8_t> body;
    std::string etag;
    std::string last_modified;
    std::vector<std::pair<std::string, std::string>> vary_req_headers;
    bool vary_star = false;
    bool must_revalidate = false;
    bool no_cache = false;
    bool immutable = false;
    SteadyClock::time_point stored_at{};
    int64_t freshness_lifetime_ms = 0LL;
    int64_t swr_window_ms = 0LL;
};

struct TransportHttpCache {
    std::mutex mutex;
    std::list<TransportCacheEntry> lru_list;
    std::unordered_map<std::string, std::list<TransportCacheEntry>::iterator> slot_index;
    std::unordered_map<std::string, std::vector<std::string>> url_slots;
    size_t total_body_bytes = 0U;
};

void cache_erase_slot_locked(TransportHttpCache& cache, const std::string& slot_key) {
    const auto sit = cache.slot_index.find(slot_key);
    if (sit == cache.slot_index.end()) return;
    const std::string url_key = sit->second->url_key;
    cache.total_body_bytes -= sit->second->body.size();
    cache.lru_list.erase(sit->second);
    cache.slot_index.erase(sit);
    if (const auto uit = cache.url_slots.find(url_key); uit != cache.url_slots.end()) {
        auto& slots = uit->second;
        slots.erase(std::remove(slots.begin(), slots.end(), slot_key), slots.end());
        if (slots.empty()) cache.url_slots.erase(uit);
    }
}

void cache_evict_url_locked(TransportHttpCache& cache, const std::string& url_key) {
    const auto uit = cache.url_slots.find(url_key);
    if (uit == cache.url_slots.end()) return;
    const std::vector<std::string> slots = uit->second;
    for (const std::string& sk : slots) {
        cache_erase_slot_locked(cache, sk);
    }
}

void cache_evict_to_limits_locked(TransportHttpCache& cache,
                                  size_t max_entries,
                                  size_t reserve_bytes) {
    while (!cache.lru_list.empty() &&
           (cache.lru_list.size() >= max_entries ||
            (reserve_bytes <= kMaxHttpCacheTotalBytes &&
             cache.total_body_bytes + reserve_bytes > kMaxHttpCacheTotalBytes))) {
        const std::string victim_slot = cache.lru_list.back().slot_key;
        cache_erase_slot_locked(cache, victim_slot);
    }
}

bool cache_entry_matches_vary(const TransportCacheEntry& entry,
                              const GravityTransportRequest* req) {
    if (entry.vary_star) return false;
    for (const auto& [hname, hval] : entry.vary_req_headers) {
        if (find_request_header_value(req, hname) != hval) {
            return false;
        }
    }
    return true;
}

bool cache_entry_is_fresh(const TransportCacheEntry& entry,
                          const ParsedCacheControl& req_cc,
                          bool req_pragma_no_cache,
                          SteadyClock::time_point now) noexcept {
    if (entry.no_cache || req_cc.no_cache || req_pragma_no_cache) return false;
    if (req_cc.has_max_age && req_cc.max_age_sec == 0U) return false;
    if (entry.freshness_lifetime_ms <= 0LL) return false;
    const int64_t age_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - entry.stored_at).count();
    if (age_ms < 0LL || age_ms >= entry.freshness_lifetime_ms) return false;
    if (req_cc.has_max_age && age_ms > static_cast<int64_t>(req_cc.max_age_sec) * kMsPerSecond) {
        return false;
    }
    if (req_cc.has_min_fresh &&
        (entry.freshness_lifetime_ms - age_ms) < static_cast<int64_t>(req_cc.min_fresh_sec) * kMsPerSecond) {
        return false;
    }
    return true;
}

/* RFC 5861 §3: stale-while-revalidate window allows serving stale within [freshness, freshness + swr). */
bool cache_entry_is_swr_usable(const TransportCacheEntry& entry,
                               const ParsedCacheControl& req_cc,
                               bool req_pragma_no_cache,
                               SteadyClock::time_point now) noexcept {
    if (entry.no_cache || entry.must_revalidate || entry.swr_window_ms <= 0LL) return false;
    if (req_cc.no_cache || req_cc.no_store || req_pragma_no_cache || req_cc.has_min_fresh) {
        return false;
    }
    if (req_cc.has_max_age && req_cc.max_age_sec == 0U) return false;
    const int64_t age_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - entry.stored_at).count();
    if (age_ms < 0LL) return false;
    if (req_cc.has_max_age && age_ms > static_cast<int64_t>(req_cc.max_age_sec) * kMsPerSecond) {
        return false;
    }
    const int64_t swr_end_ms = entry.freshness_lifetime_ms + entry.swr_window_ms;
    return age_ms >= entry.freshness_lifetime_ms && age_ms < swr_end_ms;
}

int64_t compute_freshness_lifetime_ms(const std::vector<StoredHdr>& hdrs,
                                      const ParsedCacheControl& cc) noexcept {
    constexpr uint64_t kHeuristicFreshnessDivisor = 10ULL; /* RFC 9111 §4.2.2: 10% of age since Last-Modified */
    int64_t lifetime_sec = 0LL;
    if (cc.has_max_age) {
        const uint64_t clamped_u64 = std::min<uint64_t>(
            static_cast<uint64_t>(cc.max_age_sec), static_cast<uint64_t>(kMaxFreshnessSec));
        lifetime_sec = static_cast<int64_t>(clamped_u64);
    } else if (const StoredHdr* exp_hdr = find_stored_header(hdrs, "Expires")) {
        int64_t exp_sec = 0LL;
        if (parse_imf_fixdate(exp_hdr->value, exp_sec)) {
            int64_t ref_sec = 0LL;
            if (const StoredHdr* date_hdr = find_stored_header(hdrs, "Date");
                date_hdr == nullptr || !parse_imf_fixdate(date_hdr->value, ref_sec)) {
                ref_sec = static_cast<int64_t>(std::time(nullptr));
            }
            if (exp_sec > ref_sec) {
                const uint64_t diff_u64 =
                    static_cast<uint64_t>(exp_sec) - static_cast<uint64_t>(ref_sec);
                const uint64_t clamped_u64 =
                    std::min<uint64_t>(diff_u64, static_cast<uint64_t>(kMaxFreshnessSec));
                lifetime_sec = static_cast<int64_t>(clamped_u64);
            }
        }
    } else if (!cc.no_cache && !cc.no_store && !cc.must_revalidate) {
        /* RFC 9111 §5.4: honor legacy Pragma: no-cache when Cache-Control is absent. */
        bool pragma_no_cache = false;
        if (const StoredHdr* pr_hdr = find_stored_header(hdrs, "Pragma")) {
            pragma_no_cache = ascii_eq_ci(trim_ows(pr_hdr->value), "no-cache");
        }
        if (!pragma_no_cache) {
            if (const StoredHdr* lm_hdr = find_stored_header(hdrs, "Last-Modified")) {
                int64_t lm_sec = 0LL;
                if (parse_imf_fixdate(lm_hdr->value, lm_sec)) {
                    int64_t ref_sec = 0LL;
                    if (const StoredHdr* date_hdr = find_stored_header(hdrs, "Date");
                        date_hdr == nullptr || !parse_imf_fixdate(date_hdr->value, ref_sec)) {
                        ref_sec = static_cast<int64_t>(std::time(nullptr));
                    }
                    if (ref_sec > lm_sec) {
                        const uint64_t since_mod =
                            static_cast<uint64_t>(ref_sec) - static_cast<uint64_t>(lm_sec);
                        const uint64_t heur_sec = since_mod / kHeuristicFreshnessDivisor;
                        const uint64_t clamped_u64 =
                            std::min<uint64_t>(heur_sec, static_cast<uint64_t>(kMaxFreshnessSec));
                        lifetime_sec = static_cast<int64_t>(clamped_u64);
                    }
                }
            }
        }
    }
    if (lifetime_sec <= 0LL) return 0LL;
    /* RFC 9111 §4.2.3: deduct response Age header from freshness lifetime. */
    if (const StoredHdr* age_hdr = find_stored_header(hdrs, "Age")) {
        const std::string_view age_sv = trim_ows(age_hdr->value);
        if (!age_sv.empty()) {
            uint64_t age_sec = 0ULL;
            bool age_ok = true;
            for (char ch : age_sv) {
                if (ch < '0' || ch > '9') { age_ok = false; break; }
                const uint64_t d = static_cast<uint64_t>(ch - '0');
                if (age_sec < static_cast<uint64_t>(kMaxFreshnessSec)) {
                    age_sec = age_sec * static_cast<uint64_t>(kDecimalBase) + d;
                }
            }
            if (age_ok) {
                if (age_sec >= static_cast<uint64_t>(lifetime_sec)) return 0LL;
                lifetime_sec -= static_cast<int64_t>(age_sec);
            }
        }
    }
    return lifetime_sec * kMsPerSecond;
}

void populate_cache_entry_metadata(TransportCacheEntry& entry,
                                   const GravityTransportRequest* req,
                                   const std::vector<StoredHdr>& hdrs,
                                   const ParsedCacheControl& cc,
                                   SteadyClock::time_point now) {
    entry.no_cache = cc.no_cache;
    entry.must_revalidate = cc.must_revalidate;
    entry.immutable = cc.immutable;
    entry.stored_at = now;
    entry.freshness_lifetime_ms = compute_freshness_lifetime_ms(hdrs, cc);
    entry.swr_window_ms =
        cc.has_swr ? (static_cast<int64_t>(cc.swr_sec) * kMsPerSecond) : 0LL;

    if (const StoredHdr* et = find_stored_header(hdrs, "ETag")) {
        entry.etag = et->value;
    }
    if (const StoredHdr* lm = find_stored_header(hdrs, "Last-Modified")) {
        entry.last_modified = lm->value;
    }

    entry.vary_star = false;
    entry.vary_req_headers.clear();
    std::vector<std::string> vary_names;
    for (const StoredHdr& h : hdrs) {
        if (!ascii_eq_ci(h.name, "Vary")) continue;
        size_t pos = 0U;
        const std::string_view vsv(h.value);
        while (pos < vsv.size()) {
            const size_t comma = vsv.find(',', pos);
            const std::string_view tok = trim_ows(
                comma == std::string_view::npos ? vsv.substr(pos) : vsv.substr(pos, comma - pos));
            pos = (comma == std::string_view::npos) ? vsv.size() : (comma + 1U);
            if (tok == "*") {
                entry.vary_star = true;
                vary_names.clear();
                break;
            }
            if (!tok.empty()) {
                vary_names.push_back(ascii_lower(tok));
            }
        }
        if (entry.vary_star) break;
    }
    if (!entry.vary_star && !vary_names.empty()) {
        std::sort(vary_names.begin(), vary_names.end());
        vary_names.erase(std::unique(vary_names.begin(), vary_names.end()), vary_names.end());
        for (const std::string& vn : vary_names) {
            entry.vary_req_headers.emplace_back(vn, find_request_header_value(req, vn));
        }
    }
    entry.slot_key = entry.url_key;
    entry.slot_key.push_back('\0');
    for (const auto& [k, v] : entry.vary_req_headers) {
        entry.slot_key.append(k);
        entry.slot_key.push_back('=');
        entry.slot_key.append(v);
        entry.slot_key.push_back('\x1F');
    }
}

void merge_304_headers(std::vector<StoredHdr>& cached_hdrs,
                       const std::vector<StoredHdr>& resp304_hdrs) {
    std::vector<std::string> updated_lower;
    updated_lower.reserve(resp304_hdrs.size());
    for (const StoredHdr& nh : resp304_hdrs) {
        if (ascii_eq_ci(nh.name, "Content-Length") ||
            ascii_eq_ci(nh.name, "Transfer-Encoding") ||
            ascii_eq_ci(nh.name, "Connection") ||
            ascii_eq_ci(nh.name, "X-Content-Type-Options")) {
            continue;
        }
        updated_lower.push_back(ascii_lower(nh.name));
    }
    std::erase_if(cached_hdrs, [&](const StoredHdr& oh) {
        const std::string olo = ascii_lower(oh.name);
        return std::find(updated_lower.begin(), updated_lower.end(), olo) != updated_lower.end();
    });
    for (const StoredHdr& nh : resp304_hdrs) {
        if (ascii_eq_ci(nh.name, "Content-Length") ||
            ascii_eq_ci(nh.name, "Transfer-Encoding") ||
            ascii_eq_ci(nh.name, "Connection") ||
            ascii_eq_ci(nh.name, "X-Content-Type-Options")) {
            continue;
        }
        cached_hdrs.push_back(nh);
    }
}

} /* namespace */

#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
struct CachedCurlEasy {
    std::string host_key;
    CURL* easy = nullptr;
    SteadyClock::time_point last_used{};
};
#elif defined(_WIN32)
struct CachedWinHttpConn {
    bool is_https = false;
    uint16_t port = 0U;
    std::wstring host;
    HINTERNET h_connect = nullptr;
    SteadyClock::time_point last_used{};
};
struct CachedWinHttpDnsEntry {
    std::wstring ipv4_literal;
    SteadyClock::time_point expires_at{};
};
#endif

struct GravityNetCurlTransport {
    const GravityAllocator* allocator = nullptr;
    GravityNetCurlConfig config{};
    uint32_t eff_max_conns_per_host = GRAVITY_NET_CURL_DEFAULT_MAX_CONNS_PER_HOST;
    uint32_t eff_max_total_conns = GRAVITY_NET_CURL_DEFAULT_MAX_TOTAL_CONNS;
    uint32_t eff_keepalive_idle_ms = GRAVITY_NET_CURL_DEFAULT_KEEPALIVE_IDLE_MS;
    uint32_t eff_max_http_cache_entries = GRAVITY_NET_MAX_CACHE_ENTRIES;
    mutable std::mutex pool_mutex;
    mutable TransportHttpCache http_cache;
#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
    mutable CURLSH* curl_share = nullptr;
    mutable std::array<std::mutex, CURL_LOCK_DATA_LAST> share_mutexes;
    mutable std::vector<CachedCurlEasy> pooled_easies;
#elif defined(_WIN32)
    mutable HINTERNET pooled_session = nullptr;
    mutable std::vector<CachedWinHttpConn> pooled_conns;
    mutable std::unordered_set<std::wstring> http2_fallback_hosts;
    mutable std::unordered_map<std::wstring, CachedWinHttpDnsEntry> ipv4_dns_cache;
#endif
};

namespace {

#if defined(GRAVITY_NET_CURL_USE_LIBCURL)

std::once_flag g_curl_init_once;

void on_curl_share_lock(CURL*, curl_lock_data data, curl_lock_access, void* userptr) {
    auto* tr = static_cast<const GravityNetCurlTransport*>(userptr);
    if (tr == nullptr) return;
    const size_t idx = static_cast<size_t>(data);
    if (idx < tr->share_mutexes.size()) {
        tr->share_mutexes[idx].lock();
    }
}

void on_curl_share_unlock(CURL*, curl_lock_data data, void* userptr) {
    auto* tr = static_cast<const GravityNetCurlTransport*>(userptr);
    if (tr == nullptr) return;
    const size_t idx = static_cast<size_t>(data);
    if (idx < tr->share_mutexes.size()) {
        tr->share_mutexes[idx].unlock();
    }
}

void prune_expired_curl_locked(const GravityNetCurlTransport* tr, SteadyClock::time_point now) {
    const auto idle_limit = std::chrono::milliseconds(tr->eff_keepalive_idle_ms);
    auto it = tr->pooled_easies.begin();
    while (it != tr->pooled_easies.end()) {
        if (it->easy == nullptr || (now - it->last_used) >= idle_limit) {
            if (it->easy != nullptr) curl_easy_cleanup(it->easy);
            it = tr->pooled_easies.erase(it);
        } else {
            ++it;
        }
    }
}

struct CurlWriteBuf {
    std::vector<uint8_t> body;
    size_t max_bytes = GRAVITY_NET_CURL_DEFAULT_MAX_RESPONSE_BYTES;
    bool overflow = false;
    const GravityHttpStreamCallbacks* stream_cbs = nullptr;
    GravityStatus stream_err = GRAVITY_OK;
};

struct CurlHeaderBuf {
    std::vector<StoredHdr> headers;
    CURL* curl = nullptr;
    const GravityHttpStreamCallbacks* stream_cbs = nullptr;
    bool headers_sent = false;
    uint16_t status_code = 0U;
};

size_t on_curl_write(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* wb = static_cast<CurlWriteBuf*>(userdata);
    if (wb == nullptr) return 0U;
    size_t total = 0U;
    if (!gravity_checked_mul_size(size, nmemb, &total)) {
        wb->overflow = true;
        return 0U;
    }
    if (wb->stream_cbs != nullptr) {
        if (wb->stream_cbs->on_chunk != nullptr && total > 0U) {
            const GravityStatus st = wb->stream_cbs->on_chunk(
                reinterpret_cast<const uint8_t*>(ptr), total, wb->stream_cbs->user_ctx);
            if (st != GRAVITY_OK) {
                wb->stream_err = st;
                return 0U;
            }
        }
        return total;
    }
    size_t next_sz = 0U;
    if (!gravity_checked_add_size(wb->body.size(), total, &next_sz) || next_sz > wb->max_bytes) {
        wb->overflow = true;
        return 0U;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(ptr);
    wb->body.insert(wb->body.end(), bytes, bytes + total);
    return total;
}

size_t on_curl_header(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* hb = static_cast<CurlHeaderBuf*>(userdata);
    const size_t total = size * nitems;
    if (hb == nullptr || total == 0U) return total;
    const std::string_view line(buffer, total);
    if (line.starts_with("HTTP/")) {
        hb->headers.clear();
        hb->headers_sent = false;
        hb->status_code = 0U;
        if (hb->curl != nullptr) {
            long code = 0L;
            curl_easy_getinfo(hb->curl, CURLINFO_RESPONSE_CODE, &code);
            hb->status_code = static_cast<uint16_t>(code);
        }
        return total;
    }
    const std::string_view trimmed = trim_ows(line);
    if (trimmed.empty()) {
        if (hb->stream_cbs != nullptr && !hb->headers_sent && hb->status_code >= kHttpStatusOkMin &&
            hb->stream_cbs->on_headers != nullptr) {
            hb->headers_sent = true;
            std::vector<GravityHttpHeaderView> views;
            views.reserve(hb->headers.size());
            for (const StoredHdr& h : hb->headers) {
                views.push_back(GravityHttpHeaderView{
                    GravityStrSpan{h.name.data(), h.name.size()},
                    GravityStrSpan{h.value.data(), h.value.size()}});
            }
            hb->stream_cbs->on_headers(hb->status_code, views.data(), views.size(),
                                       hb->stream_cbs->user_ctx);
        }
        return total;
    }
    const size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view name = trim_ows(line.substr(0U, colon));
        const std::string_view val = trim_ows(line.substr(colon + 1U));
        if (!name.empty()) {
            hb->headers.push_back(StoredHdr{std::string(name), std::string(val)});
        }
    }
    return total;
}

GravityStatus execute_network_raw(const GravityNetCurlTransport* tr,
                                  const GravityTransportRequest* req,
                                  const std::vector<StoredHdr>& extra_headers,
                                  uint16_t* out_status,
                                  std::vector<StoredHdr>* out_hdrs,
                                  std::vector<uint8_t>* out_body,
                                  const GravityHttpStreamCallbacks* stream_cbs) {
    std::call_once(g_curl_init_once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });

    const GravityStrSpan scheme_sp = gravity_url_scheme(req->url);
    const std::string_view scheme(scheme_sp.data != nullptr ? scheme_sp.data : "", scheme_sp.length);
    if (scheme != "http" && scheme != "https") {
        return GRAVITY_ERR_INVALID_ARG;
    }

    const GravityStrSpan href_sp = gravity_url_href(req->url);
    const std::string href(href_sp.data != nullptr ? href_sp.data : "", href_sp.length);
    const GravityStrSpan host_sp = gravity_url_hostname(req->url);
    uint16_t port = gravity_url_port(req->url);
    if (port == GRAVITY_URL_DEFAULT_PORT_NONE) {
        port = static_cast<uint16_t>(
            (scheme == "https") ? GRAVITY_URL_HTTPS_PORT : GRAVITY_URL_HTTP_PORT);
    }
    constexpr size_t kHostKeyPortSlack = 12U;
    std::string host_key;
    host_key.reserve(scheme.size() + host_sp.length + kHostKeyPortSlack);
    host_key.append(scheme);
    host_key.push_back('|');
    if (host_sp.data != nullptr && host_sp.length > 0U) {
        host_key.append(host_sp.data, host_sp.length);
    }
    host_key.push_back(':');
    host_key.append(std::to_string(port));

    const bool use_pool = !tr->config.disable_connection_pool;
    CURL* curl = nullptr;
    CURLSH* share_handle = nullptr;
    if (use_pool) {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        const SteadyClock::time_point now = SteadyClock::now();
        prune_expired_curl_locked(tr, now);
        if (tr->curl_share == nullptr) {
            tr->curl_share = curl_share_init();
            if (tr->curl_share != nullptr) {
                curl_share_setopt(tr->curl_share, CURLSHOPT_LOCKFUNC, &on_curl_share_lock);
                curl_share_setopt(tr->curl_share, CURLSHOPT_UNLOCKFUNC, &on_curl_share_unlock);
                curl_share_setopt(tr->curl_share, CURLSHOPT_USERDATA,
                                  const_cast<GravityNetCurlTransport*>(tr));
                curl_share_setopt(tr->curl_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
                curl_share_setopt(tr->curl_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
                /* Per CURLSHOPT_SHARE(3), CURL_LOCK_DATA_CONNECT is unsafe across concurrent
                   threads; connection reuse is handled safely via per-easy pooled_easies. */
            }
        }
        share_handle = tr->curl_share;
        /* LIFO match on same host_key for hottest persistent socket, else reuse any idle handle. */
        for (size_t i = tr->pooled_easies.size(); i > 0U; --i) {
            if (tr->pooled_easies[i - 1U].host_key == host_key) {
                curl = tr->pooled_easies[i - 1U].easy;
                tr->pooled_easies.erase(tr->pooled_easies.begin() + static_cast<ptrdiff_t>(i - 1U));
                curl_easy_reset(curl);
                break;
            }
        }
        if (curl == nullptr && !tr->pooled_easies.empty()) {
            curl = tr->pooled_easies.back().easy;
            tr->pooled_easies.pop_back();
            curl_easy_reset(curl);
        }
    }
    if (curl == nullptr) {
        curl = curl_easy_init();
        if (curl == nullptr) {
            return GRAVITY_ERR_OOM;
        }
    }

    CurlWriteBuf wb{};
    wb.max_bytes = tr->config.max_response_bytes > 0U
                       ? tr->config.max_response_bytes
                       : static_cast<size_t>(GRAVITY_NET_CURL_DEFAULT_MAX_RESPONSE_BYTES);
    wb.stream_cbs = stream_cbs;
    CurlHeaderBuf hb{};
    hb.curl = curl;
    hb.stream_cbs = stream_cbs;

    curl_easy_setopt(curl, CURLOPT_URL, href.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    /* Disable libcurl redirects so Gravity's Fetch/CSP/CORS/CookieJar loop handles hops */
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(tr->config.connect_timeout_ms));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(tr->config.transfer_timeout_ms));
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, tr->config.verify_tls_peer ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, tr->config.verify_tls_peer ? 2L : 0L);
    if (use_pool) {
        if (share_handle != nullptr) {
            curl_easy_setopt(curl, CURLOPT_SHARE, share_handle);
        }
        curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, static_cast<long>(tr->eff_max_total_conns));
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 0L);
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 0L);
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
#ifdef CURLOPT_PIPEWAIT
        if (tr->config.enable_http2) {
            curl_easy_setopt(curl, CURLOPT_PIPEWAIT, 1L);
        }
#endif
#ifdef CURLOPT_HAPPY_EYEBALLS_TIMEOUT_MS
        /* RFC 8305 §5: Connection Attempt Delay (250 ms) prevents multi-second IPv6 blackhole stalls. */
        static constexpr long kHappyEyeballsDelayMs = 250L;
        curl_easy_setopt(curl, CURLOPT_HAPPY_EYEBALLS_TIMEOUT_MS, kHappyEyeballsDelayMs);
#endif
#ifdef CURLOPT_TCP_FASTOPEN
        curl_easy_setopt(curl, CURLOPT_TCP_FASTOPEN, 1L);
#endif
    } else {
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 1L);
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
    }
#ifdef CURL_HTTP_VERSION_2TLS
    if (tr->config.enable_http2) {
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    }
#endif
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     tr->config.user_agent != nullptr ? tr->config.user_agent : kDefaultUserAgent);

    if (req->method == GRAVITY_HTTP_HEAD) {
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    } else if (req->method != GRAVITY_HTTP_GET) {
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method_str(req->method));
    }

    if (req->body != nullptr && req->body_len > 0U) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req->body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req->body_len));
    }

    struct curl_slist* slist = nullptr;
    for (size_t i = 0U; i < req->header_count; ++i) {
        std::string line;
        line.append(req->headers[i].name.data, req->headers[i].name.length);
        line.append(": ");
        line.append(req->headers[i].value.data, req->headers[i].value.length);
        struct curl_slist* next = curl_slist_append(slist, line.c_str());
        if (next != nullptr) slist = next;
    }
    for (const StoredHdr& eh : extra_headers) {
        std::string line;
        line.reserve(eh.name.size() + eh.value.size() + 2U);
        line.append(eh.name);
        line.append(": ");
        line.append(eh.value);
        struct curl_slist* next = curl_slist_append(slist, line.c_str());
        if (next != nullptr) slist = next;
    }
    if (slist != nullptr) {
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, slist);
    }

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &on_curl_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wb);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &on_curl_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hb);

    const CURLcode rc = curl_easy_perform(curl);
    long status_code = 0L;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);

    if (slist != nullptr) {
        curl_slist_free_all(slist);
    }
    const bool reusable =
        use_pool && rc == CURLE_OK && !wb.overflow && wb.stream_err == GRAVITY_OK;
    if (reusable) {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        const SteadyClock::time_point now = SteadyClock::now();
        prune_expired_curl_locked(tr, now);
        size_t host_count = 0U;
        for (const CachedCurlEasy& e : tr->pooled_easies) {
            if (e.host_key == host_key) ++host_count;
        }
        if (host_count < static_cast<size_t>(tr->eff_max_conns_per_host)) {
            while (tr->pooled_easies.size() >= static_cast<size_t>(tr->eff_max_total_conns)) {
                curl_easy_cleanup(tr->pooled_easies.front().easy);
                tr->pooled_easies.erase(tr->pooled_easies.begin());
            }
            tr->pooled_easies.push_back(CachedCurlEasy{std::move(host_key), curl, now});
            curl = nullptr;
        }
    }
    if (curl != nullptr) {
        curl_easy_cleanup(curl);
    }

    if (wb.stream_err != GRAVITY_OK) return wb.stream_err;
    if (wb.overflow) return GRAVITY_ERR_BUDGET_EXCEEDED;
    if (rc != CURLE_OK) return GRAVITY_ERR_IO;

    if (stream_cbs != nullptr) {
        if (!hb.headers_sent && stream_cbs->on_headers != nullptr) {
            std::vector<GravityHttpHeaderView> views;
            views.reserve(hb.headers.size());
            for (const StoredHdr& h : hb.headers) {
                views.push_back(GravityHttpHeaderView{
                    GravityStrSpan{h.name.data(), h.name.size()},
                    GravityStrSpan{h.value.data(), h.value.size()}});
            }
            stream_cbs->on_headers(static_cast<uint16_t>(status_code), views.data(),
                                   views.size(), stream_cbs->user_ctx);
        }
        return GRAVITY_OK;
    }

    if (out_status != nullptr) *out_status = static_cast<uint16_t>(status_code);
    if (out_hdrs != nullptr) *out_hdrs = std::move(hb.headers);
    if (out_body != nullptr) *out_body = std::move(wb.body);
    return GRAVITY_OK;
}

#elif defined(_WIN32)

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(const wchar_t* ws, size_t wlen) {
    if (ws == nullptr || wlen == 0U) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(wlen), out.data(), n, nullptr, nullptr);
    return out;
}

void prune_expired_winhttp_locked(const GravityNetCurlTransport* tr, SteadyClock::time_point now) {
    const auto idle_limit = std::chrono::milliseconds(tr->eff_keepalive_idle_ms);
    auto it = tr->pooled_conns.begin();
    while (it != tr->pooled_conns.end()) {
        if (it->h_connect == nullptr || (now - it->last_used) >= idle_limit) {
            if (it->h_connect != nullptr) WinHttpCloseHandle(it->h_connect);
            it = tr->pooled_conns.erase(it);
        } else {
            ++it;
        }
    }
}

/* RFC 8305 Happy Eyeballs v2 DNS fast-path: resolve IPv4 A record via ws2_32.dll dynamically
   so hosts whose upstream DNS blackholes IPv6 AAAA do not stall WinHTTP for 3s per origin,
   while preserving the real hostname in WinHttpConnect for TLS SNI, X.509 validation, and Host. */
bool is_ip_or_localhost_wide(const std::wstring& w_host) noexcept {
    if (w_host.empty()) return true;
    if (w_host == L"localhost" || w_host == L"LOCALHOST") return true;
    bool all_ipv4_chars = true;
    for (wchar_t ch : w_host) {
        if (ch == L':' || ch == L'[' || ch == L']') return true;
        if (!((ch >= L'0' && ch <= L'9') || ch == L'.')) {
            all_ipv4_chars = false;
        }
    }
    return all_ipv4_chars;
}

bool parse_ipv4_dotted_netorder(const char* str, uint32_t& out_net_ip) noexcept {
    if (str == nullptr || str[0] == '\0') return false;
    constexpr size_t kIpv4OctetCount = 4U;
    constexpr unsigned int kIpv4Octet2Shift = kIpv4OctetBits * 2U;
    constexpr unsigned int kIpv4Octet3Shift = kIpv4OctetBits * 3U;
    uint32_t octets[kIpv4OctetCount] = {};
    size_t idx = 0U;
    const char* p = str;
    while (*p != '\0' && idx < kIpv4OctetCount) {
        if (*p < '0' || *p > '9') return false;
        uint32_t val = 0U;
        while (*p >= '0' && *p <= '9') {
            val = val * static_cast<uint32_t>(kDecimalBase) + static_cast<uint32_t>(*p - '0');
            if (val > kIpv4MaxOctetVal) return false;
            ++p;
        }
        octets[idx++] = val;
        if (idx < kIpv4OctetCount) {
            if (*p != '.') return false;
            ++p;
        }
    }
    if (idx != kIpv4OctetCount || *p != '\0') return false;
    out_net_ip = octets[0] | (octets[1] << kIpv4OctetBits) |
                 (octets[2] << kIpv4Octet2Shift) | (octets[3] << kIpv4Octet3Shift);
    return out_net_ip != 0U;
}

std::wstring format_ipv4_netorder_wide(uint32_t net_ip) {
    constexpr unsigned int kIpv4Octet2Shift = kIpv4OctetBits * 2U;
    constexpr unsigned int kIpv4Octet3Shift = kIpv4OctetBits * 3U;
    return std::to_wstring(net_ip & kIpv4OctetMask) + L"." +
           std::to_wstring((net_ip >> kIpv4OctetBits) & kIpv4OctetMask) + L"." +
           std::to_wstring((net_ip >> kIpv4Octet2Shift) & kIpv4OctetMask) + L"." +
           std::to_wstring((net_ip >> kIpv4Octet3Shift) & kIpv4OctetMask);
}

std::wstring resolve_ipv4_fast_literal(const GravityNetCurlTransport* tr,
                                       const std::wstring& w_host) {
    if (tr == nullptr || is_ip_or_localhost_wide(w_host)) return {};
    const SteadyClock::time_point now = SteadyClock::now();
    {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        const auto it = tr->ipv4_dns_cache.find(w_host);
        if (it != tr->ipv4_dns_cache.end() && now < it->second.expires_at) {
            return it->second.ipv4_literal;
        }
    }

    using GetNetworkParamsFn = DWORD(WINAPI*)(PFIXED_INFO, PULONG);
    using DnsQueryWFn = DNS_STATUS(WINAPI*)(PCWSTR, WORD, DWORD, PVOID, PDNS_RECORDW*, PVOID*);
    using DnsRecordListFreeFn = VOID(WINAPI*)(PVOID, DNS_FREE_TYPE);
    using WsaStartupFn = int(WSAAPI*)(WORD, LPWSADATA);
    using GetAddrInfoWFn = INT(WSAAPI*)(PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*);
    using FreeAddrInfoWFn = VOID(WSAAPI*)(PADDRINFOW);

    struct WinDnsDynamic {
        HMODULE iphlp_mod = nullptr;
        HMODULE dns_mod = nullptr;
        HMODULE ws2_mod = nullptr;
        GetNetworkParamsFn get_net_params = nullptr;
        DnsQueryWFn dns_query_w = nullptr;
        DnsRecordListFreeFn dns_free = nullptr;
        GetAddrInfoWFn get_addr_w = nullptr;
        FreeAddrInfoWFn free_addr_w = nullptr;
        std::array<uint32_t, kMaxOsIpv4DnsServers> os_ipv4_dns{};
        size_t os_ipv4_dns_count = 0U;
        bool ws2_ready = false;

        WinDnsDynamic() {
            iphlp_mod = LoadLibraryW(L"iphlpapi.dll");
            dns_mod = LoadLibraryW(L"dnsapi.dll");
            if (iphlp_mod != nullptr && dns_mod != nullptr) {
                get_net_params = reinterpret_cast<GetNetworkParamsFn>(
                    reinterpret_cast<void*>(GetProcAddress(iphlp_mod, "GetNetworkParams")));
                dns_query_w = reinterpret_cast<DnsQueryWFn>(
                    reinterpret_cast<void*>(GetProcAddress(dns_mod, "DnsQuery_W")));
                dns_free = reinterpret_cast<DnsRecordListFreeFn>(
                    reinterpret_cast<void*>(GetProcAddress(dns_mod, "DnsRecordListFree")));
                if (get_net_params != nullptr && dns_query_w != nullptr && dns_free != nullptr) {
                    ULONG buf_len = 0UL;
                    if (get_net_params(nullptr, &buf_len) == ERROR_BUFFER_OVERFLOW && buf_len > 0UL) {
                        std::vector<uint8_t> buf(static_cast<size_t>(buf_len));
                        auto* fi = reinterpret_cast<PFIXED_INFO>(buf.data());
                        if (get_net_params(fi, &buf_len) == ERROR_SUCCESS) {
                            for (PIP_ADDR_STRING cur = &fi->DnsServerList;
                                 cur != nullptr && os_ipv4_dns_count < kMaxOsIpv4DnsServers;
                                 cur = cur->Next) {
                                uint32_t net_ip = 0U;
                                if (parse_ipv4_dotted_netorder(cur->IpAddress.String, net_ip)) {
                                    os_ipv4_dns[os_ipv4_dns_count++] = net_ip;
                                }
                            }
                        }
                    }
                }
            }
            ws2_mod = LoadLibraryW(L"ws2_32.dll");
            if (ws2_mod != nullptr) {
                const auto wsa_start = reinterpret_cast<WsaStartupFn>(
                    reinterpret_cast<void*>(GetProcAddress(ws2_mod, "WSAStartup")));
                get_addr_w = reinterpret_cast<GetAddrInfoWFn>(
                    reinterpret_cast<void*>(GetProcAddress(ws2_mod, "GetAddrInfoW")));
                free_addr_w = reinterpret_cast<FreeAddrInfoWFn>(
                    reinterpret_cast<void*>(GetProcAddress(ws2_mod, "FreeAddrInfoW")));
                if (wsa_start != nullptr && get_addr_w != nullptr && free_addr_w != nullptr) {
                    WSADATA wd{};
                    if (wsa_start(kWinSockVersion2_2, &wd) == 0) {
                        ws2_ready = true;
                    }
                }
            }
        }
    };
    static const WinDnsDynamic s_dns;
    std::wstring resolved;

    /* RFC 8305 Happy Eyeballs DNS fast-path: query the OS-configured IPv4 DNS servers directly
       via dnsapi.dll so dead link-local IPv6 DNS servers (e.g. fe80::1) cannot stall A lookups
       for 3s per origin; fall back to GetAddrInfoW for hosts-file or IPv6-only networks. */
    if (s_dns.dns_query_w != nullptr && s_dns.dns_free != nullptr && s_dns.os_ipv4_dns_count > 0U) {
        struct LocalIp4DnsArray {
            DWORD AddrCount = 0UL;
            IP4_ADDRESS AddrArray[kMaxOsIpv4DnsServers]{};
        } srv_list;
        srv_list.AddrCount = static_cast<DWORD>(s_dns.os_ipv4_dns_count);
        for (size_t i = 0U; i < s_dns.os_ipv4_dns_count; ++i) {
            srv_list.AddrArray[i] = static_cast<IP4_ADDRESS>(s_dns.os_ipv4_dns[i]);
        }
        PDNS_RECORDW recs = nullptr;
        if (s_dns.dns_query_w(w_host.c_str(), DNS_TYPE_A, DNS_QUERY_STANDARD,
                              &srv_list, &recs, nullptr) == ERROR_SUCCESS &&
            recs != nullptr) {
            for (PDNS_RECORDW cur = recs; cur != nullptr; cur = cur->pNext) {
                if (cur->wType == DNS_TYPE_A) {
                    resolved = format_ipv4_netorder_wide(static_cast<uint32_t>(cur->Data.A.IpAddress));
                    break;
                }
            }
            s_dns.dns_free(recs, DnsFreeRecordList);
        }
    }

    if (resolved.empty() && s_dns.ws2_ready) {
        ADDRINFOW hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        PADDRINFOW res = nullptr;
        if (s_dns.get_addr_w(w_host.c_str(), nullptr, &hints, &res) == 0 && res != nullptr) {
            for (PADDRINFOW cur = res; cur != nullptr; cur = cur->ai_next) {
                if (cur->ai_family == AF_INET && cur->ai_addr != nullptr &&
                    cur->ai_addrlen >= sizeof(sockaddr_in)) {
                    const auto* sin = reinterpret_cast<const sockaddr_in*>(cur->ai_addr);
                    resolved = format_ipv4_netorder_wide(static_cast<uint32_t>(sin->sin_addr.S_un.S_addr));
                    break;
                }
            }
            s_dns.free_addr_w(res);
        }
    }

    std::lock_guard<std::mutex> lock(tr->pool_mutex);
    if (tr->ipv4_dns_cache.size() >= kMaxWinHttpDnsCacheEntries) {
        tr->ipv4_dns_cache.clear();
    }
    tr->ipv4_dns_cache[w_host] = CachedWinHttpDnsEntry{
        resolved, now + std::chrono::seconds(kWinHttpDnsCacheTtlSec)};
    return resolved;
}

void configure_winhttp_session(HINTERNET h_session, const GravityNetCurlTransport* tr) {
    const int conn_ms = static_cast<int>(tr->config.connect_timeout_ms);
    const int xfer_ms = static_cast<int>(tr->config.transfer_timeout_ms);
    WinHttpSetTimeouts(h_session, conn_ms, conn_ms, xfer_ms, xfer_ms);
#ifdef WINHTTP_OPTION_MAX_CONNS_PER_SERVER
    DWORD max_per_host = static_cast<DWORD>(tr->eff_max_conns_per_host);
    (void)WinHttpSetOption(h_session, WINHTTP_OPTION_MAX_CONNS_PER_SERVER,
                           &max_per_host, sizeof(max_per_host));
#endif
#ifdef WINHTTP_OPTION_MAX_CONNS_PER_1_0_SERVER
    DWORD max_per_host_10 = static_cast<DWORD>(tr->eff_max_conns_per_host);
    (void)WinHttpSetOption(h_session, WINHTTP_OPTION_MAX_CONNS_PER_1_0_SERVER,
                           &max_per_host_10, sizeof(max_per_host_10));
#endif
#ifdef WINHTTP_OPTION_DECOMPRESSION
    DWORD decomp_flags = WINHTTP_DECOMPRESSION_FLAG_ALL;
    (void)WinHttpSetOption(h_session, WINHTTP_OPTION_DECOMPRESSION,
                           &decomp_flags, sizeof(decomp_flags));
#endif
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
    if (tr->config.enable_http2) {
        DWORD h2_flag = WINHTTP_PROTOCOL_FLAG_HTTP2;
        (void)WinHttpSetOption(h_session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL,
                               &h2_flag, sizeof(h2_flag));
    }
#endif
#ifdef WINHTTP_OPTION_IPV6_FAST_FALLBACK
    /* RFC 8305 Happy Eyeballs: race IPv4 rapidly when IPv6 SYN stalls instead of waiting 3s/host. */
    BOOL ipv6_fast_fallback = TRUE;
    (void)WinHttpSetOption(h_session, WINHTTP_OPTION_IPV6_FAST_FALLBACK,
                           &ipv6_fast_fallback, sizeof(ipv6_fast_fallback));
#endif
#ifdef WINHTTP_OPTION_TCP_FAST_OPEN
    BOOL tcp_fast_open = TRUE;
    (void)WinHttpSetOption(h_session, WINHTTP_OPTION_TCP_FAST_OPEN,
                           &tcp_fast_open, sizeof(tcp_fast_open));
#endif
#ifdef WINHTTP_OPTION_TLS_FALSE_START
    BOOL tls_false_start = TRUE;
    (void)WinHttpSetOption(h_session, WINHTTP_OPTION_TLS_FALSE_START,
                           &tls_false_start, sizeof(tls_false_start));
#endif
}

GravityStatus execute_network_raw(const GravityNetCurlTransport* tr,
                                  const GravityTransportRequest* req,
                                  const std::vector<StoredHdr>& extra_headers,
                                  uint16_t* out_status,
                                  std::vector<StoredHdr>* out_hdrs,
                                  std::vector<uint8_t>* out_body,
                                  const GravityHttpStreamCallbacks* stream_cbs) {
    const GravityStrSpan scheme_sp = gravity_url_scheme(req->url);
    const std::string_view scheme(scheme_sp.data != nullptr ? scheme_sp.data : "", scheme_sp.length);
    const bool is_https = (scheme == "https");
    if (scheme != "http" && !is_https) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    const GravityStrSpan host_sp = gravity_url_hostname(req->url);
    const std::wstring w_host = utf8_to_wide(
        std::string_view(host_sp.data != nullptr ? host_sp.data : "", host_sp.length));
    if (w_host.empty()) {
        return GRAVITY_ERR_SYNTAX;
    }

    uint16_t port = gravity_url_port(req->url);
    if (port == GRAVITY_URL_DEFAULT_PORT_NONE) {
        port = static_cast<uint16_t>(is_https ? GRAVITY_URL_HTTPS_PORT : GRAVITY_URL_HTTP_PORT);
    }

    const GravityStrSpan path_sp = gravity_url_pathname(req->url);
    const GravityStrSpan query_sp = gravity_url_search(req->url);
    std::string target;
    if (path_sp.data != nullptr && path_sp.length > 0U) {
        target.append(path_sp.data, path_sp.length);
    } else {
        target = "/";
    }
    if (query_sp.data != nullptr && query_sp.length > 0U) {
        target.append(query_sp.data, query_sp.length);
    }
    const std::wstring w_target = utf8_to_wide(target);
    const std::wstring w_ua = utf8_to_wide(
        tr->config.user_agent != nullptr ? tr->config.user_agent : kDefaultUserAgent);

    const bool use_pool = !tr->config.disable_connection_pool;
    HINTERNET owned_session = nullptr;
    HINTERNET h_session = nullptr;
    if (use_pool) {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        if (tr->pooled_session == nullptr) {
            tr->pooled_session = WinHttpOpen(
                w_ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS, 0);
            if (tr->pooled_session != nullptr) {
                configure_winhttp_session(tr->pooled_session, tr);
            }
        }
        h_session = tr->pooled_session;
    } else {
        owned_session = WinHttpOpen(
            w_ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0);
        if (owned_session != nullptr) {
            configure_winhttp_session(owned_session, tr);
        }
        h_session = owned_session;
    }
    if (h_session == nullptr) {
        return GRAVITY_ERR_IO;
    }

    bool conn_from_pool = false;
    auto acquire_conn = [&]() -> HINTERNET {
        conn_from_pool = false;
        if (use_pool) {
            std::lock_guard<std::mutex> lock(tr->pool_mutex);
            prune_expired_winhttp_locked(tr, SteadyClock::now());
            /* LIFO lookup prioritizes the warmest active keep-alive connection. */
            for (size_t i = tr->pooled_conns.size(); i > 0U; --i) {
                CachedWinHttpConn& c = tr->pooled_conns[i - 1U];
                if (c.is_https == is_https && c.port == port && c.host == w_host &&
                    c.h_connect != nullptr) {
                    HINTERNET hc = c.h_connect;
                    tr->pooled_conns.erase(tr->pooled_conns.begin() + static_cast<ptrdiff_t>(i - 1U));
                    conn_from_pool = true;
                    return hc;
                }
            }
        }
        return WinHttpConnect(h_session, w_host.c_str(), static_cast<INTERNET_PORT>(port), 0);
    };
    auto release_conn = [&](HINTERNET hc, bool reusable) {
        if (hc == nullptr) return;
        if (use_pool && reusable) {
            std::lock_guard<std::mutex> lock(tr->pool_mutex);
            const SteadyClock::time_point now = SteadyClock::now();
            prune_expired_winhttp_locked(tr, now);
            size_t host_count = 0U;
            for (const CachedWinHttpConn& c : tr->pooled_conns) {
                if (c.is_https == is_https && c.port == port && c.host == w_host) {
                    ++host_count;
                }
            }
            if (host_count < static_cast<size_t>(tr->eff_max_conns_per_host)) {
                while (tr->pooled_conns.size() >= static_cast<size_t>(tr->eff_max_total_conns)) {
                    WinHttpCloseHandle(tr->pooled_conns.front().h_connect);
                    tr->pooled_conns.erase(tr->pooled_conns.begin());
                }
                tr->pooled_conns.push_back(CachedWinHttpConn{is_https, port, w_host, hc, now});
                return;
            }
        }
        WinHttpCloseHandle(hc);
    };

    HINTERNET h_connect = acquire_conn();
    if (h_connect == nullptr) {
        if (owned_session != nullptr) WinHttpCloseHandle(owned_session);
        return GRAVITY_ERR_IO;
    }

    const std::wstring w_method = utf8_to_wide(method_str(req->method));
    const DWORD flags = is_https ? WINHTTP_FLAG_SECURE : 0UL;
    std::wstring hdr_block;
    for (size_t i = 0U; i < req->header_count; ++i) {
        std::string line;
        line.append(req->headers[i].name.data, req->headers[i].name.length);
        line.append(": ");
        line.append(req->headers[i].value.data, req->headers[i].value.length);
        line.append("\r\n");
        hdr_block.append(utf8_to_wide(line));
    }
    for (const StoredHdr& eh : extra_headers) {
        std::string line;
        line.reserve(eh.name.size() + eh.value.size() + 4U);
        line.append(eh.name);
        line.append(": ");
        line.append(eh.value);
        line.append("\r\n");
        hdr_block.append(utf8_to_wide(line));
    }

    HINTERNET h_request = nullptr;
    BOOL req_ok = FALSE;
    bool host_skips_http2 = false;
    if (tr->config.enable_http2) {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        host_skips_http2 = (tr->http2_fallback_hosts.find(w_host) != tr->http2_fallback_hosts.end());
    }
    const bool is_idempotent = (req->method == GRAVITY_HTTP_GET || req->method == GRAVITY_HTTP_HEAD);
    const bool can_try_http2 = (tr->config.enable_http2 && !host_skips_http2);
    /* Retry idempotent GET/HEAD only on stale pooled keep-alive sockets or immediate HTTP/2
       negotiation failures (never double-wait a fresh timeout, DNS, or connection-refused stall). */
    const bool allow_retry = is_idempotent && (conn_from_pool || can_try_http2);
    const int max_attempts = allow_retry ? kMaxGetRetryAttempts : 1;
    bool fell_back_from_http2 = false;
#ifdef WINHTTP_OPTION_RESOLUTION_HOSTNAME
    /* Apply cached IPv4 literal on every request (including pooled HINTERNET connections, since
       WINHTTP_OPTION_RESOLUTION_HOSTNAME is per-request and WinHTTP may open a fresh TCP socket). */
    const std::wstring fast_ipv4_host = resolve_ipv4_fast_literal(tr, w_host);
#endif
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        h_request = WinHttpOpenRequest(
            h_connect, w_method.c_str(), w_target.c_str(), nullptr, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (h_request == nullptr) {
            release_conn(h_connect, false);
            if (attempt == 0 && allow_retry) {
                h_connect = WinHttpConnect(h_session, w_host.c_str(), static_cast<INTERNET_PORT>(port), 0);
                if (h_connect != nullptr) continue;
            }
            if (owned_session != nullptr) WinHttpCloseHandle(owned_session);
            return GRAVITY_ERR_IO;
        }

#ifdef WINHTTP_OPTION_RESOLUTION_HOSTNAME
        if (!fast_ipv4_host.empty()) {
            (void)WinHttpSetOption(
                h_request, WINHTTP_OPTION_RESOLUTION_HOSTNAME,
                const_cast<wchar_t*>(fast_ipv4_host.c_str()),
                static_cast<DWORD>((fast_ipv4_host.size() + 1U) * sizeof(wchar_t)));
        }
#endif

        DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(h_request, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy));
        if (!use_pool) {
            DWORD disable_flags = WINHTTP_DISABLE_KEEP_ALIVE;
            (void)WinHttpSetOption(h_request, WINHTTP_OPTION_DISABLE_FEATURE,
                                   &disable_flags, sizeof(disable_flags));
        }
#ifdef WINHTTP_OPTION_DECOMPRESSION
        DWORD decomp_flags = WINHTTP_DECOMPRESSION_FLAG_ALL;
        (void)WinHttpSetOption(h_request, WINHTTP_OPTION_DECOMPRESSION, &decomp_flags, sizeof(decomp_flags));
#endif
        bool tried_http2 = false;
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
        if (can_try_http2 && attempt == 0) {
            DWORD h2_flag = WINHTTP_PROTOCOL_FLAG_HTTP2;
            (void)WinHttpSetOption(h_request, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &h2_flag, sizeof(h2_flag));
            tried_http2 = true;
        }
#endif
        if (is_https && !tr->config.verify_tls_peer) {
            DWORD sec_flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                              SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
            WinHttpSetOption(h_request, WINHTTP_OPTION_SECURITY_FLAGS, &sec_flags, sizeof(sec_flags));
        }

        const BOOL sent = WinHttpSendRequest(
            h_request,
            hdr_block.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr_block.c_str(),
            hdr_block.empty() ? 0UL : static_cast<DWORD>(hdr_block.size()),
            req->body != nullptr && req->body_len > 0U ? const_cast<uint8_t*>(req->body)
                                                       : WINHTTP_NO_REQUEST_DATA,
            static_cast<DWORD>(req->body_len),
            static_cast<DWORD>(req->body_len),
            0);
        const BOOL recvd = sent ? WinHttpReceiveResponse(h_request, nullptr) : FALSE;
        if (sent && recvd) {
            req_ok = TRUE;
            if (fell_back_from_http2) {
                std::lock_guard<std::mutex> lock(tr->pool_mutex);
                if (tr->http2_fallback_hosts.size() < kMaxHttp2FallbackHosts) {
                    tr->http2_fallback_hosts.insert(w_host);
                }
            }
            break;
        }
        const DWORD win_err = GetLastError();
        WinHttpCloseHandle(h_request);
        h_request = nullptr;
        release_conn(h_connect, false);
        h_connect = nullptr;
        const bool is_hard_net_fail =
            (win_err == ERROR_WINHTTP_TIMEOUT ||
             win_err == ERROR_WINHTTP_NAME_NOT_RESOLVED ||
             win_err == ERROR_WINHTTP_CANNOT_CONNECT);
        const bool should_retry =
            (attempt == 0 && allow_retry && (conn_from_pool || (tried_http2 && !is_hard_net_fail)));
        if (should_retry) {
            if (tried_http2 && !conn_from_pool) fell_back_from_http2 = true;
            h_connect = WinHttpConnect(h_session, w_host.c_str(), static_cast<INTERNET_PORT>(port), 0);
            if (h_connect != nullptr) continue;
        }
        break;
    }
    if (!req_ok || h_request == nullptr) {
        release_conn(h_connect, false);
        if (owned_session != nullptr) WinHttpCloseHandle(owned_session);
        return GRAVITY_ERR_IO;
    }

    DWORD status_code = 0;
    DWORD status_sz = sizeof(status_code);
    WinHttpQueryHeaders(h_request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_sz,
                        WINHTTP_NO_HEADER_INDEX);

    DWORD raw_hdr_bytes = 0;
    WinHttpQueryHeaders(h_request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &raw_hdr_bytes, WINHTTP_NO_HEADER_INDEX);
    std::vector<StoredHdr> parsed_hdrs;
    if (raw_hdr_bytes > 0U) {
        std::wstring raw_hdr_w(raw_hdr_bytes / sizeof(wchar_t) + 1U, L'\0');
        if (WinHttpQueryHeaders(h_request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                raw_hdr_w.data(), &raw_hdr_bytes, WINHTTP_NO_HEADER_INDEX)) {
            const std::string raw_utf8 = wide_to_utf8(raw_hdr_w.data(), raw_hdr_bytes / sizeof(wchar_t));
            size_t pos = 0U;
            while (pos < raw_utf8.size()) {
                size_t eol = raw_utf8.find('\n', pos);
                if (eol == std::string::npos) eol = raw_utf8.size();
                const std::string_view line = trim_ows(std::string_view(raw_utf8).substr(pos, eol - pos));
                pos = eol + 1U;
                if (line.empty() || line.starts_with("HTTP/")) continue;
                const size_t colon = line.find(':');
                if (colon != std::string_view::npos) {
                    const std::string_view n = trim_ows(line.substr(0U, colon));
                    const std::string_view v = trim_ows(line.substr(colon + 1U));
                    if (!n.empty()) {
                        parsed_hdrs.push_back(StoredHdr{std::string(n), std::string(v)});
                    }
                }
            }
        }
    }

    if (stream_cbs != nullptr && stream_cbs->on_headers != nullptr) {
        std::vector<GravityHttpHeaderView> views;
        views.reserve(parsed_hdrs.size());
        for (const StoredHdr& h : parsed_hdrs) {
            views.push_back(GravityHttpHeaderView{
                GravityStrSpan{h.name.data(), h.name.size()},
                GravityStrSpan{h.value.data(), h.value.size()}});
        }
        stream_cbs->on_headers(static_cast<uint16_t>(status_code), views.data(), views.size(),
                               stream_cbs->user_ctx);
    }

    const size_t max_bytes = tr->config.max_response_bytes > 0U
                                 ? tr->config.max_response_bytes
                                 : static_cast<size_t>(GRAVITY_NET_CURL_DEFAULT_MAX_RESPONSE_BYTES);
    std::vector<uint8_t> body;
    if (stream_cbs == nullptr) {
        DWORD content_len = 0;
        DWORD cl_sz = sizeof(content_len);
        if (WinHttpQueryHeaders(h_request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &content_len, &cl_sz,
                                WINHTTP_NO_HEADER_INDEX) &&
            content_len > 0 && static_cast<size_t>(content_len) <= max_bytes) {
            body.reserve(static_cast<size_t>(content_len));
        }
    }
    std::vector<uint8_t> chunk;
    bool overflow = false;
    bool io_err = false;
    GravityStatus stream_err = GRAVITY_OK;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(h_request, &avail)) {
            io_err = true;
            break;
        }
        if (avail == 0) {
            break;
        }
        while (avail > 0) {
            const DWORD want = static_cast<DWORD>(std::min<size_t>(avail, kReadChunkBytes));
            if (stream_cbs != nullptr) {
                chunk.resize(want);
                DWORD read_bytes = 0;
                if (!WinHttpReadData(h_request, chunk.data(), want, &read_bytes)) {
                    io_err = true;
                    break;
                }
                if (read_bytes == 0) break;
                if (stream_cbs->on_chunk != nullptr) {
                    stream_err = stream_cbs->on_chunk(chunk.data(), read_bytes, stream_cbs->user_ctx);
                    if (stream_err != GRAVITY_OK) break;
                }
                avail = avail >= read_bytes ? (avail - read_bytes) : 0;
            } else {
                size_t next_sz = 0U;
                if (!gravity_checked_add_size(body.size(), want, &next_sz) || next_sz > max_bytes) {
                    overflow = true;
                    break;
                }
                const size_t old_sz = body.size();
                body.resize(next_sz);
                DWORD read_bytes = 0;
                if (!WinHttpReadData(h_request, body.data() + old_sz, want, &read_bytes)) {
                    io_err = true;
                    break;
                }
                body.resize(old_sz + read_bytes);
                if (read_bytes == 0) {
                    break;
                }
                avail = avail >= read_bytes ? (avail - read_bytes) : 0;
            }
        }
        if (overflow || io_err || stream_err != GRAVITY_OK) break;
    }

    WinHttpCloseHandle(h_request);
    release_conn(h_connect, !overflow && !io_err && stream_err == GRAVITY_OK);
    if (owned_session != nullptr) {
        WinHttpCloseHandle(owned_session);
    }

    if (stream_err != GRAVITY_OK) return stream_err;
    if (overflow) return GRAVITY_ERR_BUDGET_EXCEEDED;
    if (io_err) return GRAVITY_ERR_IO;
    if (stream_cbs != nullptr) return GRAVITY_OK;

    if (out_status != nullptr) *out_status = static_cast<uint16_t>(status_code);
    if (out_hdrs != nullptr) *out_hdrs = std::move(parsed_hdrs);
    if (out_body != nullptr) *out_body = std::move(body);
    return GRAVITY_OK;
}

#else

GravityStatus execute_network_raw(const GravityNetCurlTransport*,
                                  const GravityTransportRequest*,
                                  const std::vector<StoredHdr>&,
                                  uint16_t*,
                                  std::vector<StoredHdr>*,
                                  std::vector<uint8_t>*,
                                  const GravityHttpStreamCallbacks*) {
    return GRAVITY_ERR_INVALID_ARG;
}

#endif

GravityStatus execute_backend_ex(const GravityNetCurlTransport* tr,
                                 const GravityTransportRequest* req,
                                 GravityTransportResponse* out_resp,
                                 const GravityHttpStreamCallbacks* stream_cbs) {
    const bool cache_active = tr->config.enable_http_cache && stream_cbs == nullptr;
    const GravityStrSpan href_sp = gravity_url_href(req->url);
    const std::string url_key(href_sp.data != nullptr ? href_sp.data : "", href_sp.length);

    if (cache_active && is_unsafe_http_method(req->method) && !url_key.empty()) {
        /* RFC 9111 §4.4: Unsafe methods invalidate stored responses for the target URI. */
        std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
        cache_evict_url_locked(tr->http_cache, url_key);
    }

    const bool can_cache_get =
        cache_active && req->method == GRAVITY_HTTP_GET && !url_key.empty() &&
        !request_has_header(req, "Authorization") &&
        !request_has_header(req, "Range") &&
        !request_has_header(req, "If-None-Match") &&
        !request_has_header(req, "If-Modified-Since");

    ParsedCacheControl req_cc{};
    bool req_pragma_no_cache = false;
    if (can_cache_get) {
        req_cc = parse_all_request_cache_control(req);
        req_pragma_no_cache = !req_cc.present && request_has_pragma_no_cache(req);
    }

    std::vector<StoredHdr> extra_cond_headers;
    std::string reval_slot_key;
    bool had_revalidatable_entry = false;
    if (can_cache_get && !req_cc.no_store) {
        std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
        const auto uit = tr->http_cache.url_slots.find(url_key);
        if (uit != tr->http_cache.url_slots.end()) {
            const SteadyClock::time_point now = SteadyClock::now();
            for (const std::string& sk : uit->second) {
                const auto sit = tr->http_cache.slot_index.find(sk);
                if (sit == tr->http_cache.slot_index.end()) continue;
                auto entry_it = sit->second;
                if (!cache_entry_matches_vary(*entry_it, req)) continue;

                const bool fresh = cache_entry_is_fresh(*entry_it, req_cc, req_pragma_no_cache, now);
                const bool swr_ok =
                    !fresh && cache_entry_is_swr_usable(*entry_it, req_cc, req_pragma_no_cache, now);
                if (fresh || swr_ok) {
                    /* Promote to MRU head on fresh or SWR hit. */
                    tr->http_cache.lru_list.splice(tr->http_cache.lru_list.begin(),
                                                   tr->http_cache.lru_list, entry_it);
                    std::vector<StoredHdr> hdr_copy = entry_it->headers;
                    const std::vector<uint8_t> body_copy = entry_it->body;
                    const uint16_t sc = entry_it->status_code;
                    return finalize_response(tr->allocator, sc, std::move(hdr_copy),
                                             body_copy, out_resp);
                }
                if (!had_revalidatable_entry &&
                    (!entry_it->etag.empty() || !entry_it->last_modified.empty())) {
                    if (!entry_it->etag.empty()) {
                        extra_cond_headers.push_back(StoredHdr{"If-None-Match", entry_it->etag});
                    }
                    if (!entry_it->last_modified.empty()) {
                        extra_cond_headers.push_back(
                            StoredHdr{"If-Modified-Since", entry_it->last_modified});
                    }
                    reval_slot_key = sk;
                    had_revalidatable_entry = true;
                }
            }
        }
    }

    uint16_t status_code = 0U;
    std::vector<StoredHdr> resp_hdrs;
    std::vector<uint8_t> resp_body;
    const GravityStatus st = execute_network_raw(
        tr, req, extra_cond_headers, &status_code, &resp_hdrs, &resp_body, stream_cbs);
    if (st != GRAVITY_OK || stream_cbs != nullptr) {
        return st;
    }

    if (can_cache_get && !req_cc.no_store) {
        const SteadyClock::time_point now = SteadyClock::now();
        if (status_code == kHttpStatusNotModified && had_revalidatable_entry) {
            std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
            const auto sit = tr->http_cache.slot_index.find(reval_slot_key);
            if (sit != tr->http_cache.slot_index.end()) {
                auto entry_it = sit->second;
                merge_304_headers(entry_it->headers, resp_hdrs);
                const ParsedCacheControl resp_cc = parse_all_response_cache_control(entry_it->headers);
                std::vector<StoredHdr> merged_hdrs = entry_it->headers;
                const std::vector<uint8_t> cached_body = entry_it->body;
                const uint16_t cached_status = entry_it->status_code;
                if (resp_cc.no_store) {
                    /* RFC 9111 §3.2: evict stored representation when 304 forbids caching. */
                    cache_erase_slot_locked(tr->http_cache, reval_slot_key);
                } else {
                    const std::string old_slot = entry_it->slot_key;
                    populate_cache_entry_metadata(*entry_it, req, entry_it->headers, resp_cc, now);
                    if (entry_it->vary_star) {
                        cache_erase_slot_locked(tr->http_cache, old_slot);
                    } else {
                        if (entry_it->slot_key != old_slot) {
                            const std::string new_slot = entry_it->slot_key;
                            tr->http_cache.slot_index.erase(old_slot);
                            if (const auto dup = tr->http_cache.slot_index.find(new_slot);
                                dup != tr->http_cache.slot_index.end()) {
                                cache_erase_slot_locked(tr->http_cache, new_slot);
                            }
                            tr->http_cache.slot_index[new_slot] = entry_it;
                            auto& slots = tr->http_cache.url_slots[url_key];
                            std::replace(slots.begin(), slots.end(), old_slot, new_slot);
                        }
                        tr->http_cache.lru_list.splice(tr->http_cache.lru_list.begin(),
                                                       tr->http_cache.lru_list, entry_it);
                    }
                }
                return finalize_response(tr->allocator, cached_status, std::move(merged_hdrs),
                                         cached_body, out_resp);
            }
        } else if (status_code >= kHttpStatusOkMin && status_code < kHttpStatusRedirectMin &&
                   resp_body.size() <= kMaxHttpCacheTotalBytes) {
            const ParsedCacheControl resp_cc = parse_all_response_cache_control(resp_hdrs);
            if (resp_cc.no_store) {
                /* RFC 9111 §3: no-store must not be cached and evicts stale prior representations. */
                std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
                cache_evict_url_locked(tr->http_cache, url_key);
            } else {
                const int64_t fresh_ms = compute_freshness_lifetime_ms(resp_hdrs, resp_cc);
                const bool has_validator =
                    find_stored_header(resp_hdrs, "ETag") != nullptr ||
                    find_stored_header(resp_hdrs, "Last-Modified") != nullptr;
                const bool swr_cacheable =
                    resp_cc.has_swr && resp_cc.swr_sec > 0U && !resp_cc.must_revalidate && !resp_cc.no_cache;
                if (fresh_ms > 0LL || swr_cacheable || has_validator) {
                    TransportCacheEntry entry{};
                    entry.url_key = url_key;
                    entry.status_code = status_code;
                    entry.headers = resp_hdrs;
                    entry.body = resp_body;
                    populate_cache_entry_metadata(entry, req, resp_hdrs, resp_cc, now);
                    if (entry.vary_star) {
                        std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
                        cache_evict_url_locked(tr->http_cache, url_key);
                    } else {
                        std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
                        const std::string slot_key = entry.slot_key;
                        if (tr->http_cache.slot_index.contains(slot_key)) {
                            cache_erase_slot_locked(tr->http_cache, slot_key);
                        }
                        for (;;) {
                            const auto uit = tr->http_cache.url_slots.find(url_key);
                            if (uit == tr->http_cache.url_slots.end() ||
                                uit->second.size() < kMaxCacheVariantsPerUrl ||
                                uit->second.empty()) {
                                break;
                            }
                            const std::string oldest = uit->second.front();
                            cache_erase_slot_locked(tr->http_cache, oldest);
                        }
                        const size_t max_entries =
                            std::max<size_t>(1U, static_cast<size_t>(tr->eff_max_http_cache_entries));
                        cache_evict_to_limits_locked(tr->http_cache, max_entries, entry.body.size());
                        const size_t bsz = entry.body.size();
                        tr->http_cache.lru_list.push_front(std::move(entry));
                        tr->http_cache.slot_index[slot_key] = tr->http_cache.lru_list.begin();
                        tr->http_cache.url_slots[url_key].push_back(slot_key);
                        tr->http_cache.total_body_bytes += bsz;
                    }
                }
            }
        }
    }

    if (cache_active && is_unsafe_http_method(req->method) &&
        status_code >= kHttpStatusOkMin && status_code < kHttpStatusClientErrorMin) {
        auto invalidate_same_origin_rel = [&](std::string_view hname) {
            const StoredHdr* h = find_stored_header(resp_hdrs, hname);
            if (h == nullptr || h->value.empty()) return;
            GravityUrl* rel_u = nullptr;
            if (gravity_url_parse(h->value.data(), h->value.size(), req->url, tr->allocator, &rel_u) ==
                    GRAVITY_OK &&
                rel_u != nullptr) {
                const GravityOrigin req_orig = gravity_url_origin(req->url);
                const GravityOrigin rel_orig = gravity_url_origin(rel_u);
                if (gravity_origin_same(&req_orig, &rel_orig)) {
                    const GravityStrSpan rhref = gravity_url_href(rel_u);
                    if (rhref.data != nullptr && rhref.length > 0U) {
                        std::lock_guard<std::mutex> lock(tr->http_cache.mutex);
                        cache_evict_url_locked(tr->http_cache, std::string(rhref.data, rhref.length));
                    }
                }
                gravity_url_destroy(rel_u);
            }
        };
        invalidate_same_origin_rel("Location");
        invalidate_same_origin_rel("Content-Location");
    }

    return finalize_response(tr->allocator, status_code, std::move(resp_hdrs), resp_body, out_resp);
}

GravityStatus port_execute_thunk(const GravityTransportRequest* req,
                                 GravityTransportResponse* out_resp,
                                 void* user_ctx) {
    const auto* tr = static_cast<const GravityNetCurlTransport*>(user_ctx);
    if (tr == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_resp, 0, sizeof(*out_resp));
    return execute_backend_ex(tr, req, out_resp, nullptr);
}

GravityStatus port_execute_stream_thunk(const GravityTransportRequest* req,
                                        const GravityHttpStreamCallbacks* callbacks,
                                        void* user_ctx) {
    const auto* tr = static_cast<const GravityNetCurlTransport*>(user_ctx);
    if (tr == nullptr || req == nullptr || req->url == nullptr || callbacks == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    return execute_backend_ex(tr, req, nullptr, callbacks);
}

} /* namespace */

extern "C" {

GravityNetCurlConfig gravity_net_curl_default_config(void) {
    GravityNetCurlConfig cfg{};
    cfg.allocator = nullptr;
    cfg.connect_timeout_ms = GRAVITY_NET_CURL_DEFAULT_CONNECT_TIMEOUT_MS;
    cfg.transfer_timeout_ms = GRAVITY_NET_CURL_DEFAULT_TRANSFER_TIMEOUT_MS;
    cfg.max_response_bytes = GRAVITY_NET_CURL_DEFAULT_MAX_RESPONSE_BYTES;
    cfg.verify_tls_peer = true;
    cfg.enable_http2 = true;
    cfg.user_agent = kDefaultUserAgent;
    /* Wave 0 ABI slots remain zero-initialized by default for strict backwards compatibility. */
    cfg.max_connections_per_host = 0U;
    cfg.max_total_connections = 0U;
    cfg.keepalive_idle_timeout_ms = 0U;
    cfg.disable_connection_pool = false;
    cfg.enable_http_cache = false;
    cfg.max_http_cache_entries = 0U;
    return cfg;
}

GravityStatus gravity_net_curl_transport_create(const GravityNetCurlConfig* config,
                                                GravityNetCurlTransport** out_transport) {
    if (out_transport == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_transport = nullptr;
    const GravityNetCurlConfig eff =
        config != nullptr ? *config : gravity_net_curl_default_config();
    const GravityAllocator* alloc =
        eff.allocator != nullptr ? eff.allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityNetCurlTransport),
                                      alignof(GravityNetCurlTransport));
    if (mem == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    auto* tr = new (mem) GravityNetCurlTransport{};
    tr->allocator = alloc;
    tr->config = eff;
    tr->config.allocator = alloc;
    tr->eff_max_conns_per_host =
        eff.max_connections_per_host > 0U
            ? eff.max_connections_per_host
            : static_cast<uint32_t>(GRAVITY_NET_CURL_DEFAULT_MAX_CONNS_PER_HOST);
    tr->eff_max_total_conns =
        eff.max_total_connections > 0U
            ? eff.max_total_connections
            : static_cast<uint32_t>(GRAVITY_NET_CURL_DEFAULT_MAX_TOTAL_CONNS);
    if (tr->eff_max_total_conns < tr->eff_max_conns_per_host) {
        tr->eff_max_total_conns = tr->eff_max_conns_per_host;
    }
    tr->eff_keepalive_idle_ms =
        eff.keepalive_idle_timeout_ms > 0U
            ? eff.keepalive_idle_timeout_ms
            : static_cast<uint32_t>(GRAVITY_NET_CURL_DEFAULT_KEEPALIVE_IDLE_MS);
    tr->eff_max_http_cache_entries =
        eff.max_http_cache_entries > 0U
            ? eff.max_http_cache_entries
            : static_cast<uint32_t>(GRAVITY_NET_MAX_CACHE_ENTRIES);
    *out_transport = tr;
    return GRAVITY_OK;
}

void gravity_net_curl_transport_destroy(GravityNetCurlTransport* transport) {
    if (transport == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(transport->pool_mutex);
#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
        for (CachedCurlEasy& e : transport->pooled_easies) {
            if (e.easy != nullptr) {
                curl_easy_cleanup(e.easy);
            }
        }
        transport->pooled_easies.clear();
        if (transport->curl_share != nullptr) {
            curl_share_cleanup(transport->curl_share);
            transport->curl_share = nullptr;
        }
#elif defined(_WIN32)
        for (CachedWinHttpConn& c : transport->pooled_conns) {
            if (c.h_connect != nullptr) {
                WinHttpCloseHandle(c.h_connect);
            }
        }
        transport->pooled_conns.clear();
        if (transport->pooled_session != nullptr) {
            WinHttpCloseHandle(transport->pooled_session);
            transport->pooled_session = nullptr;
        }
#endif
    }
    const GravityAllocator* alloc = transport->allocator;
    transport->~GravityNetCurlTransport();
    gravity_free_aligned(alloc, transport, sizeof(GravityNetCurlTransport),
                         alignof(GravityNetCurlTransport));
}

GravityTransportPort gravity_net_curl_transport_port(GravityNetCurlTransport* transport) {
    GravityTransportPort port{};
    port.execute = &port_execute_thunk;
    port.user_ctx = transport;
    port.execute_stream = &port_execute_stream_thunk;
    return port;
}

const char* gravity_net_curl_backend_name(void) {
#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
    return "libcurl";
#elif defined(_WIN32)
    return "winhttp";
#else
    return "unsupported";
#endif
}

} /* extern "C" */
