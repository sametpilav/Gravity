#include "gravity/net/net.h"
#include "gravity/core/spec_constants.h"
#include "net_internal.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <list>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using gravity::net_internal::ascii_lower;
using gravity::net_internal::CachedHttpEntry;
using gravity::net_internal::effective_now_epoch_sec;
using gravity::net_internal::find_header_ci;
using gravity::net_internal::parse_http_date_sec;
using gravity::net_internal::StoredHeader;
using gravity::net_internal::trim_ws;

/* RFC 9111 §1.2.2 delta-seconds saturation bound (2^31 - 1) & bounded per-URL Vary slots. */
constexpr int64_t kMaxRfc9111DeltaSec = static_cast<int64_t>(INT32_MAX);
constexpr size_t kMaxCacheVariantsPerUrl = 8U;
constexpr uint16_t kCacheInvalidateStatusSentinel = 0U;

bool parse_delta_seconds_clamped(std::string_view sv, int64_t& out) noexcept {
    if (sv.empty()) return false;
    const uint64_t ucap = static_cast<uint64_t>(kMaxRfc9111DeltaSec);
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

std::string normalize_http_field_value(std::string_view raw) {
    const std::string trimmed = trim_ws(raw);
    std::string out;
    out.reserve(trimmed.size());
    bool in_ws = false;
    for (char ch : trimmed) {
        if (ch == ' ' || ch == '\t') {
            if (!in_ws) {
                out.push_back(' ');
                in_ws = true;
            }
        } else {
            out.push_back(ch);
            in_ws = false;
        }
    }
    return out;
}

/* RFC 9110 §5.3 & RFC 9111 §4.1: combine repeated selecting headers with normalized OWS. */
std::string combine_normalized_headers_ci(const std::vector<StoredHeader>& headers,
                                          std::string_view name_lower) {
    std::string combined;
    bool any = false;
    for (const StoredHeader& h : headers) {
        if (ascii_lower(h.name) == name_lower) {
            if (any) combined.append(", ");
            combined.append(normalize_http_field_value(h.value));
            any = true;
        }
    }
    return combined;
}

struct ParsedRfc9111CacheControl {
    bool present = false;
    bool no_store = false;
    bool no_cache = false;
    bool must_revalidate = false;
    bool immutable = false;
    bool has_max_age = false;
    int64_t max_age_sec = 0;
    bool has_swr = false;
    int64_t swr_sec = 0;
    bool has_min_fresh = false;
    int64_t min_fresh_sec = 0;
    bool has_max_stale = false;
    int64_t max_stale_sec = kMaxRfc9111DeltaSec;
};

/* RFC 9111 §5.2 & RFC 5861 §3: quote-aware Cache-Control parser combining all header lines. */
ParsedRfc9111CacheControl parse_all_cache_control(const std::vector<StoredHeader>& headers) {
    ParsedRfc9111CacheControl cc{};
    for (const StoredHeader& h : headers) {
        if (ascii_lower(h.name) != "cache-control") continue;
        cc.present = true;
        const std::string_view raw = h.value;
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
            const std::string tok = trim_ws(raw.substr(start, pos - start));
            if (pos < raw.size() && raw[pos] == ',') ++pos;
            if (tok.empty()) continue;

            const size_t eq = tok.find('=');
            const std::string name = ascii_lower(trim_ws(eq == std::string::npos ? tok : tok.substr(0U, eq)));
            std::string val = (eq == std::string::npos) ? std::string{} : trim_ws(tok.substr(eq + 1U));
            if (val.size() >= 2U && val.front() == '"' && val.back() == '"') {
                val = val.substr(1U, val.size() - 2U);
            }

            if (name == "no-store") {
                cc.no_store = true;
            } else if (name == "no-cache") {
                cc.no_cache = true;
            } else if (name == "must-revalidate") {
                cc.must_revalidate = true;
            } else if (name == "immutable") {
                cc.immutable = true;
            } else if (name == "max-age") {
                /* RFC 9111 §5.2.2.10: private browser caches honor max-age and ignore s-maxage. */
                int64_t sec = 0;
                if (parse_delta_seconds_clamped(val, sec)) {
                    cc.has_max_age = true;
                    cc.max_age_sec = sec;
                }
            } else if (name == "stale-while-revalidate") {
                int64_t sec = 0;
                if (parse_delta_seconds_clamped(val, sec)) {
                    cc.has_swr = true;
                    cc.swr_sec = sec;
                }
            } else if (name == "min-fresh") {
                int64_t sec = 0;
                if (parse_delta_seconds_clamped(val, sec)) {
                    cc.has_min_fresh = true;
                    cc.min_fresh_sec = sec;
                }
            } else if (name == "max-stale") {
                cc.has_max_stale = true;
                if (val.empty()) {
                    cc.max_stale_sec = kMaxRfc9111DeltaSec;
                } else {
                    int64_t sec = 0;
                    if (parse_delta_seconds_clamped(val, sec)) {
                        cc.max_stale_sec = sec;
                    }
                }
            }
        }
    }
    return cc;
}

bool has_pragma_no_cache(const std::vector<StoredHeader>& headers) {
    for (const StoredHeader& h : headers) {
        if (ascii_lower(h.name) != "pragma") continue;
        const std::string_view raw = h.value;
        size_t pos = 0U;
        while (pos < raw.size()) {
            const size_t comma = raw.find(',', pos);
            const std::string tok = ascii_lower(trim_ws(
                comma == std::string_view::npos ? raw.substr(pos) : raw.substr(pos, comma - pos)));
            if (tok == "no-cache") return true;
            if (comma == std::string_view::npos) break;
            pos = comma + 1U;
        }
    }
    return false;
}

bool collect_vary_fields(const std::vector<StoredHeader>& resp_headers,
                         std::vector<std::string>& out_sorted_lower_fields,
                         bool& out_has_star) {
    out_sorted_lower_fields.clear();
    out_has_star = false;
    bool any_vary = false;
    for (const StoredHeader& h : resp_headers) {
        if (ascii_lower(h.name) != "vary") continue;
        any_vary = true;
        const std::string_view vsv = h.value;
        size_t pos = 0U;
        while (pos < vsv.size()) {
            const size_t comma = vsv.find(',', pos);
            const std::string tok = ascii_lower(trim_ws(
                comma == std::string_view::npos ? vsv.substr(pos) : vsv.substr(pos, comma - pos)));
            if (tok == "*") {
                out_has_star = true;
                out_sorted_lower_fields.clear();
                return true;
            }
            if (!tok.empty()) out_sorted_lower_fields.push_back(tok);
            if (comma == std::string_view::npos) break;
            pos = comma + 1U;
        }
    }
    std::sort(out_sorted_lower_fields.begin(), out_sorted_lower_fields.end());
    out_sorted_lower_fields.erase(
        std::unique(out_sorted_lower_fields.begin(), out_sorted_lower_fields.end()),
        out_sorted_lower_fields.end());
    return any_vary;
}

std::string build_cache_slot_key(
    const std::string& url_key,
    const std::vector<std::pair<std::string, std::string>>& vary_headers) {
    std::string slot = url_key;
    slot.push_back('\0');
    for (const auto& [k, v] : vary_headers) {
        slot.append(k);
        slot.push_back('=');
        slot.append(v);
        slot.push_back('\x1F');
    }
    return slot;
}

std::string default_cookie_path(std::string_view url_path) {
    if (url_path.empty() || url_path.front() != '/') return "/";
    const size_t last_slash = url_path.rfind('/');
    if (last_slash == 0U || last_slash == std::string_view::npos) return "/";
    return std::string(url_path.substr(0U, last_slash));
}

bool host_matches_cookie_domain(std::string_view req_host,
                                std::string_view cookie_domain,
                                bool host_only) {
    const std::string rh = ascii_lower(req_host);
    const std::string cd = ascii_lower(cookie_domain);
    if (host_only) return rh == cd;
    if (rh == cd) return true;
    return rh.size() > cd.size() && rh.ends_with(cd) && rh[rh.size() - cd.size() - 1U] == '.';
}

bool path_matches_cookie(std::string_view req_path, std::string_view cookie_path) {
    if (cookie_path.empty() || cookie_path == "/") return true;
    if (!req_path.starts_with(cookie_path)) return false;
    return req_path.size() == cookie_path.size() || cookie_path.back() == '/' ||
           req_path[cookie_path.size()] == '/';
}

std::string registrable_domain(std::string_view host_in) {
    const std::string host = ascii_lower(host_in);
    if (host.empty()) return {};
    std::vector<size_t> dots;
    for (size_t i = 0U; i < host.size(); ++i) {
        if (host[i] == '.') dots.push_back(i);
    }
    if (dots.empty()) return host;
    for (size_t i = 0U; i < dots.size(); ++i) {
        const std::string_view candidate = std::string_view(host).substr(dots[i] + 1U);
        if (gravity_net_is_public_suffix(candidate.data(), candidate.size())) {
            if (i == 0U) return host;
            return host.substr(dots[i - 1U] + 1U);
        }
    }
    return dots.size() >= 2U ? host.substr(dots[dots.size() - 2U] + 1U) : host;
}

bool same_schemeful_site(const GravityUrl* target_url, const GravityOrigin* site_for_cookies) {
    if (site_for_cookies == nullptr) return true;
    if (site_for_cookies->is_opaque) return false;
    const GravityOrigin targ = gravity_url_origin(target_url);
    if (targ.is_opaque) return false;
    const std::string ts = ascii_lower(std::string_view(targ.scheme.data, targ.scheme.length));
    const std::string ss = ascii_lower(
        std::string_view(site_for_cookies->scheme.data, site_for_cookies->scheme.length));
    if (ts != ss) return false;
    const std::string td = registrable_domain(std::string_view(targ.host.data, targ.host.length));
    const std::string sd = registrable_domain(
        std::string_view(site_for_cookies->host.data, site_for_cookies->host.length));
    return !td.empty() && td == sd;
}

std::string serialize_origin_key(const GravityOrigin* origin) {
    if (origin == nullptr || origin->is_opaque) return "null";
    std::string key(origin->scheme.data, origin->scheme.length);
    key.append("://");
    key.append(origin->host.data, origin->host.length);
    key.push_back(':');
    key.append(std::to_string(origin->port));
    return key;
}

GravityStatus make_owned_string(const GravityAllocator* allocator,
                                std::string_view s,
                                GravityOwnedBuffer* out_buf) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    auto* mem = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, s.size() + 1U, alignof(uint8_t)));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    if (!s.empty()) std::memcpy(mem, s.data(), s.size());
    mem[s.size()] = '\0';
    out_buf->allocator = alloc;
    out_buf->data = mem;
    out_buf->length = s.size();
    out_buf->capacity = s.size() + 1U;
    return GRAVITY_OK;
}

ParsedRfc9111CacheControl parse_cache_headers_meta(const std::vector<StoredHeader>& headers,
                                                   int64_t stored_now,
                                                   CachedHttpEntry& entry) {
    entry.stored_epoch_sec = stored_now;
    entry.nosniff = false;
    entry.no_cache = false;
    entry.must_revalidate = false;
    entry.has_max_age = false;
    entry.max_age_sec = 0;
    entry.has_date = false;
    entry.date_epoch_sec = stored_now;
    entry.initial_age_sec = 0;
    entry.has_expires = false;
    entry.expires_epoch_sec = 0;
    entry.etag.clear();
    entry.last_modified.clear();

    const ParsedRfc9111CacheControl cc = parse_all_cache_control(headers);
    entry.no_cache = cc.no_cache;
    entry.must_revalidate = cc.must_revalidate;
    entry.has_max_age = cc.has_max_age;
    entry.max_age_sec = cc.max_age_sec;

    std::string val;
    if (find_header_ci(headers, "date", &val) && parse_http_date_sec(val, &entry.date_epoch_sec)) {
        entry.has_date = true;
    }
    if (find_header_ci(headers, "expires", &val)) {
        entry.has_expires = true;
        if (!parse_http_date_sec(val, &entry.expires_epoch_sec)) {
            entry.expires_epoch_sec = 0; /* RFC 9111: invalid Expires counts as expired */
        }
    }
    if (find_header_ci(headers, "age", &val)) {
        int64_t age_sec = 0;
        if (parse_delta_seconds_clamped(trim_ws(val), age_sec)) {
            entry.initial_age_sec = age_sec;
        }
    }
    (void)find_header_ci(headers, "etag", &entry.etag);
    (void)find_header_ci(headers, "last-modified", &entry.last_modified);
    if (find_header_ci(headers, "x-content-type-options", &val) && ascii_lower(trim_ws(val)) == "nosniff") {
        entry.nosniff = true;
    }
    return cc;
}

void json_append_escaped(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        if (c == '"') out.append("\\\"");
        else if (c == '\\') out.append("\\\\");
        else if (c == '\b') out.append("\\b");
        else if (c == '\f') out.append("\\f");
        else if (c == '\n') out.append("\\n");
        else if (c == '\r') out.append("\\r");
        else if (c == '\t') out.append("\\t");
        else if (c < 0x20U) {
            char buf[8]{};
            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
            out.append(buf);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    out.push_back('"');
}

bool json_parse_string(std::string_view src, size_t& pos, std::string& out) {
    if (pos >= src.size() || src[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < src.size()) {
        const char c = src[pos++];
        if (c == '"') return true;
        if (c == '\\') {
            if (pos >= src.size()) return false;
            const char e = src[pos++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos + 4U > src.size()) return false;
                    uint32_t v = 0U;
                    for (int k = 0; k < 4; ++k) {
                        const char h = src[pos++];
                        v <<= 4U;
                        if (h >= '0' && h <= '9') v |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') v |= static_cast<uint32_t>(10 + (h - 'a'));
                        else if (h >= 'A' && h <= 'F') v |= static_cast<uint32_t>(10 + (h - 'A'));
                        else return false;
                    }
                    out.push_back(static_cast<char>(v & 0x7FU));
                    break;
                }
                default: return false;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

void json_skip_ws(std::string_view src, size_t& pos) noexcept {
    while (pos < src.size() &&
           (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\n' || src[pos] == '\r')) {
        ++pos;
    }
}

} /* namespace */

struct CookieEntry {
    std::string name;
    std::string value;
    std::string domain;
    std::string path;
    bool host_only = true;
    bool secure = false;
    bool http_only = false;
    bool has_expiry = false;
    int64_t expires_epoch_sec = 0;
    GravitySameSitePolicy same_site = GRAVITY_SAMESITE_LAX_DEFAULT;
};

struct GravityCookieJar {
    const GravityAllocator* allocator = nullptr;
    const GravityClockPort* clock = nullptr;
    std::vector<CookieEntry> cookies;
};

struct StoredCacheRecord {
    std::string url_key;
    std::string slot_key;
    CachedHttpEntry entry;
    int64_t swr_sec = 0;
    bool has_swr = false;
};

struct GravityHttpCache {
    const GravityAllocator* allocator = nullptr;
    const GravityClockPort* clock = nullptr;
    std::unordered_map<std::string, StoredCacheRecord> entries;
    std::unordered_map<std::string, std::vector<std::string>> url_slots;
    mutable std::list<std::string> lru_order;
    mutable std::unordered_map<std::string, std::list<std::string>::iterator> lru_pos;
    mutable std::unordered_map<std::string, std::string> last_reval_slot;
};

struct PreflightEntry {
    bool allow_all_methods = false;
    bool allow_all_headers = false;
    std::vector<std::string> methods_lower;
    std::vector<std::string> headers_lower;
    int64_t expires_epoch_sec = 0;
};

struct GravityPreflightCache {
    const GravityAllocator* allocator = nullptr;
    std::unordered_map<std::string, PreflightEntry> entries;
};

struct OriginStorageKv {
    std::vector<std::pair<std::string, std::string>> items;
    size_t used_bytes = 0U;
};

struct GravityStorage {
    const GravityAllocator* allocator = nullptr;
    std::string file_path;
    size_t quota_bytes = GRAVITY_NET_DEFAULT_STORAGE_QUOTA_BYTES;
    GravityStorageChangeCallback on_change = nullptr;
    void* on_change_ctx = nullptr;
    std::unordered_map<std::string, OriginStorageKv> origins;
};

struct GravityMemoryIndexedDb {
    const GravityAllocator* allocator = nullptr;
    /* key: origin|db_name -> store_name -> (record_key -> value bytes) */
    std::unordered_map<std::string,
                       std::unordered_map<std::string,
                                          std::unordered_map<std::string, std::vector<uint8_t>>>>
        databases;
};

struct OpenMemoryDb {
    GravityMemoryIndexedDb* root = nullptr;
    std::string db_key;
};

namespace {

bool load_storage_json(GravityStorage* st) {
    if (st == nullptr || st->file_path.empty()) return true;
    std::error_code ec;
    if (!std::filesystem::exists(st->file_path, ec)) return true;
    std::ifstream ifs(st->file_path, std::ios::binary);
    if (!ifs.is_open()) return false;
    const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (raw.empty()) return true;

    const std::string_view sv(raw);
    size_t pos = 0U;
    json_skip_ws(sv, pos);
    if (pos >= sv.size() || sv[pos] != '{') return false;
    ++pos;
    json_skip_ws(sv, pos);
    while (pos < sv.size() && sv[pos] != '}') {
        std::string orig_key;
        if (!json_parse_string(sv, pos, orig_key)) return false;
        json_skip_ws(sv, pos);
        if (pos >= sv.size() || sv[pos] != ':') return false;
        ++pos;
        json_skip_ws(sv, pos);
        if (pos >= sv.size() || sv[pos] != '{') return false;
        ++pos;
        json_skip_ws(sv, pos);
        OriginStorageKv kv;
        while (pos < sv.size() && sv[pos] != '}') {
            std::string k, v;
            if (!json_parse_string(sv, pos, k)) return false;
            json_skip_ws(sv, pos);
            if (pos >= sv.size() || sv[pos] != ':') return false;
            ++pos;
            json_skip_ws(sv, pos);
            if (!json_parse_string(sv, pos, v)) return false;
            kv.used_bytes += k.size() + v.size();
            kv.items.emplace_back(std::move(k), std::move(v));
            json_skip_ws(sv, pos);
            if (pos < sv.size() && sv[pos] == ',') {
                ++pos;
                json_skip_ws(sv, pos);
            }
        }
        if (pos >= sv.size() || sv[pos] != '}') return false;
        ++pos;
        st->origins[std::move(orig_key)] = std::move(kv);
        json_skip_ws(sv, pos);
        if (pos < sv.size() && sv[pos] == ',') {
            ++pos;
            json_skip_ws(sv, pos);
        }
    }
    return true;
}

GravityStatus flush_storage_json(const GravityStorage* st) {
    if (st == nullptr || st->file_path.empty()) return GRAVITY_OK;
    std::string json = "{\n";
    size_t oi = 0U;
    for (const auto& [orig, kv] : st->origins) {
        if (oi++ > 0U) json.append(",\n");
        json.append("  ");
        json_append_escaped(json, orig);
        json.append(": {");
        for (size_t i = 0U; i < kv.items.size(); ++i) {
            if (i > 0U) json.append(", ");
            json_append_escaped(json, kv.items[i].first);
            json.append(": ");
            json_append_escaped(json, kv.items[i].second);
        }
        json.push_back('}');
    }
    json.append("\n}\n");

    const std::string tmp_path = st->file_path + ".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return GRAVITY_ERR_IO;
        ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
        if (!ofs.good()) return GRAVITY_ERR_IO;
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, st->file_path, ec);
    if (ec) {
        std::filesystem::remove(st->file_path, ec);
        ec.clear();
        std::filesystem::rename(tmp_path, st->file_path, ec);
        if (ec) return GRAVITY_ERR_IO;
    }
    return GRAVITY_OK;
}

std::string make_preflight_key(const GravityOrigin* origin,
                               const GravityUrl* url,
                               GravityCredentialsMode creds) {
    const GravityStrSpan href = gravity_url_href(url);
    std::string k = serialize_origin_key(origin);
    k.push_back('|');
    k.push_back(creds == GRAVITY_CREDENTIALS_INCLUDE ? '1' : '0');
    k.push_back('|');
    k.append(href.data != nullptr ? href.data : "", href.length);
    return k;
}

} /* namespace */

namespace {

void erase_cache_slot(GravityHttpCache* cache, const std::string& slot_key) {
    auto it = cache->entries.find(slot_key);
    if (it == cache->entries.end()) return;
    const std::string url_key = it->second.url_key;
    if (const auto lit = cache->lru_pos.find(slot_key); lit != cache->lru_pos.end()) {
        cache->lru_order.erase(lit->second);
        cache->lru_pos.erase(lit);
    }
    cache->entries.erase(it);
    if (auto uit = cache->url_slots.find(url_key); uit != cache->url_slots.end()) {
        auto& slots = uit->second;
        slots.erase(std::remove(slots.begin(), slots.end(), slot_key), slots.end());
        if (slots.empty()) cache->url_slots.erase(uit);
    }
    if (auto rit = cache->last_reval_slot.find(url_key);
        rit != cache->last_reval_slot.end() && rit->second == slot_key) {
        cache->last_reval_slot.erase(rit);
    }
}

void evict_all_slots_for_url(GravityHttpCache* cache, const std::string& url_key) {
    auto uit = cache->url_slots.find(url_key);
    if (uit == cache->url_slots.end()) return;
    const std::vector<std::string> slots = uit->second;
    for (const std::string& sk : slots) {
        erase_cache_slot(cache, sk);
    }
}

} /* namespace */

namespace gravity::net_internal {

bool cache_lookup_match(const GravityHttpCache* cache,
                        const GravityUrl* url,
                        const std::vector<StoredHeader>& req_headers,
                        const GravityClockPort* req_clock,
                        const CachedHttpEntry** out_entry,
                        bool* out_needs_revalidation) noexcept {
    if (cache == nullptr || url == nullptr || out_entry == nullptr ||
        out_needs_revalidation == nullptr) {
        return false;
    }
    const ParsedRfc9111CacheControl req_cc = parse_all_cache_control(req_headers);
    if (req_cc.no_store) return false;
    const bool req_pragma_no_cache = !req_cc.present && has_pragma_no_cache(req_headers);
    const bool req_requires_reval =
        req_cc.no_cache || (req_cc.has_max_age && req_cc.max_age_sec == 0) || req_pragma_no_cache;

    const GravityStrSpan href = gravity_url_href(url);
    const std::string url_key(href.data != nullptr ? href.data : "", href.length);
    const auto uit = cache->url_slots.find(url_key);
    if (uit == cache->url_slots.end()) return false;

    const GravityClockPort* clk = (req_clock != nullptr) ? req_clock : cache->clock;
    const int64_t now = effective_now_epoch_sec(clk);

    const StoredCacheRecord* reval_cand = nullptr;
    for (const std::string& slot_key : uit->second) {
        const auto eit = cache->entries.find(slot_key);
        if (eit == cache->entries.end()) continue;
        const StoredCacheRecord& rec = eit->second;
        const CachedHttpEntry& entry = rec.entry;

        bool vary_ok = true;
        for (const auto& [vname, vval] : entry.vary_headers) {
            if (vname == "*") {
                vary_ok = false;
                break;
            }
            const std::string cur_val = combine_normalized_headers_ci(req_headers, vname);
            if (cur_val != normalize_http_field_value(vval)) {
                vary_ok = false;
                break;
            }
        }
        if (!vary_ok) continue;

        int64_t freshness = 0;
        if (entry.has_max_age) {
            freshness = entry.max_age_sec;
        } else if (entry.has_expires) {
            const int64_t origin_date = entry.has_date ? entry.date_epoch_sec : entry.stored_epoch_sec;
            freshness = (entry.expires_epoch_sec > origin_date)
                            ? std::min<int64_t>(entry.expires_epoch_sec - origin_date, kMaxRfc9111DeltaSec)
                            : 0;
        }
        const int64_t resident =
            (now > entry.stored_epoch_sec)
                ? std::min<int64_t>(now - entry.stored_epoch_sec, kMaxRfc9111DeltaSec)
                : 0;
        const int64_t current_age =
            (entry.initial_age_sec > kMaxRfc9111DeltaSec - resident)
                ? kMaxRfc9111DeltaSec
                : (entry.initial_age_sec + resident);

        const bool req_age_ok = !req_cc.has_max_age || (current_age <= req_cc.max_age_sec);
        const bool req_min_fresh_ok =
            !req_cc.has_min_fresh ||
            (freshness > current_age && (freshness - current_age) >= req_cc.min_fresh_sec);
        const bool is_fresh =
            !entry.no_cache && !req_requires_reval && (freshness > current_age) &&
            req_age_ok && req_min_fresh_ok;

        /* RFC 5861 §3: stale-while-revalidate allows serving stale within [freshness, freshness + swr)
           unless no-cache, must-revalidate, or request directives prohibit stale reuse. */
        const int64_t swr_limit =
            (rec.has_swr && rec.swr_sec > 0)
                ? ((freshness > kMaxRfc9111DeltaSec - rec.swr_sec)
                       ? kMaxRfc9111DeltaSec
                       : (freshness + rec.swr_sec))
                : freshness;
        const bool is_swr_usable =
            !is_fresh && !entry.no_cache && !entry.must_revalidate && !req_requires_reval &&
            !req_cc.has_min_fresh && req_age_ok && rec.has_swr && rec.swr_sec > 0 &&
            (current_age < swr_limit);

        if (is_fresh || is_swr_usable) {
            if (const auto lit = cache->lru_pos.find(slot_key); lit != cache->lru_pos.end()) {
                cache->lru_order.splice(cache->lru_order.begin(), cache->lru_order, lit->second);
            }
            *out_entry = &entry;
            *out_needs_revalidation = false;
            return true;
        }
        if (reval_cand == nullptr && (!entry.etag.empty() || !entry.last_modified.empty())) {
            reval_cand = &rec;
        }
    }

    if (reval_cand != nullptr) {
        cache->last_reval_slot[url_key] = reval_cand->slot_key;
        *out_entry = &reval_cand->entry;
        *out_needs_revalidation = true;
        return true;
    }
    return false;
}

void cache_store_response(GravityHttpCache* cache,
                          const GravityUrl* url,
                          uint16_t status_code,
                          const std::vector<StoredHeader>& req_headers,
                          const std::vector<StoredHeader>& resp_headers,
                          const std::vector<uint8_t>& body,
                          const GravityClockPort* req_clock) {
    if (cache == nullptr || url == nullptr) return;

    const GravityStrSpan href = gravity_url_href(url);
    const std::string url_key(href.data != nullptr ? href.data : "", href.length);

    /* RFC 9111 §4.4: status_code == 0 sentinel signals unsafe-method invalidation for url_key. */
    if (status_code == kCacheInvalidateStatusSentinel) {
        evict_all_slots_for_url(cache, url_key);
        return;
    }

    const ParsedRfc9111CacheControl resp_cc = parse_all_cache_control(resp_headers);
    if (resp_cc.no_store) {
        /* RFC 9111 §3: no-store MUST NOT be cached and evicts stale prior representations. */
        evict_all_slots_for_url(cache, url_key);
        return;
    }
    const ParsedRfc9111CacheControl req_cc = parse_all_cache_control(req_headers);
    if (req_cc.no_store) {
        return;
    }

    std::vector<std::string> vary_fields;
    bool vary_star = false;
    (void)collect_vary_fields(resp_headers, vary_fields, vary_star);
    if (vary_star) {
        /* RFC 9111 §4.1: Vary: * can never match subsequent requests; do not store and evict prior. */
        evict_all_slots_for_url(cache, url_key);
        return;
    }

    const GravityClockPort* clk = (req_clock != nullptr) ? req_clock : cache->clock;
    const int64_t now = effective_now_epoch_sec(clk);
    StoredCacheRecord rec{};
    rec.url_key = url_key;
    rec.entry.status_code = status_code;
    rec.entry.headers = resp_headers;
    rec.entry.body = body;
    const ParsedRfc9111CacheControl parsed_cc = parse_cache_headers_meta(resp_headers, now, rec.entry);
    rec.has_swr = parsed_cc.has_swr;
    rec.swr_sec = parsed_cc.swr_sec;

    const bool heuristically_cacheable =
        (status_code == GRAVITY_HTTP_STATUS_OK || status_code == GRAVITY_HTTP_STATUS_MOVED_PERMANENTLY);
    if (!heuristically_cacheable && !rec.entry.has_max_age && !rec.entry.has_expires) {
        return;
    }
    if (!rec.entry.has_max_age && !rec.entry.has_expires && !rec.has_swr &&
        rec.entry.etag.empty() && rec.entry.last_modified.empty()) {
        return;
    }

    for (const std::string& vhdr : vary_fields) {
        rec.entry.vary_headers.emplace_back(vhdr, combine_normalized_headers_ci(req_headers, vhdr));
    }
    rec.slot_key = build_cache_slot_key(url_key, rec.entry.vary_headers);
    const std::string slot_key = rec.slot_key;

    if (!cache->entries.contains(slot_key)) {
        for (;;) {
            const auto uit = cache->url_slots.find(url_key);
            if (uit == cache->url_slots.end() || uit->second.size() < kMaxCacheVariantsPerUrl ||
                uit->second.empty()) {
                break;
            }
            const std::string oldest_variant = uit->second.front();
            erase_cache_slot(cache, oldest_variant);
        }
        while (cache->entries.size() >= GRAVITY_NET_MAX_CACHE_ENTRIES && !cache->lru_order.empty()) {
            const std::string victim = cache->lru_order.back();
            erase_cache_slot(cache, victim);
        }
        cache->lru_order.push_front(slot_key);
        cache->lru_pos[slot_key] = cache->lru_order.begin();
        cache->url_slots[url_key].push_back(slot_key);
    } else if (const auto lit = cache->lru_pos.find(slot_key); lit != cache->lru_pos.end()) {
        cache->lru_order.splice(cache->lru_order.begin(), cache->lru_order, lit->second);
    }
    cache->entries[slot_key] = std::move(rec);
}

bool cache_merge_not_modified(GravityHttpCache* cache,
                              const GravityUrl* url,
                              const std::vector<StoredHeader>& not_modified_headers,
                              const GravityClockPort* req_clock,
                              CachedHttpEntry* out_merged) {
    if (cache == nullptr || url == nullptr || out_merged == nullptr) return false;
    const GravityStrSpan href = gravity_url_href(url);
    const std::string url_key(href.data != nullptr ? href.data : "", href.length);
    const auto uit = cache->url_slots.find(url_key);
    if (uit == cache->url_slots.end() || uit->second.empty()) return false;

    std::string target_slot;
    std::string etag_304;
    if (find_header_ci(not_modified_headers, "etag", &etag_304) && !etag_304.empty()) {
        for (const std::string& sk : uit->second) {
            const auto eit = cache->entries.find(sk);
            if (eit != cache->entries.end() && eit->second.entry.etag == etag_304) {
                target_slot = sk;
                break;
            }
        }
    }
    if (target_slot.empty()) {
        if (const auto rit = cache->last_reval_slot.find(url_key); rit != cache->last_reval_slot.end() &&
            cache->entries.contains(rit->second)) {
            target_slot = rit->second;
        } else {
            target_slot = uit->second.front();
        }
    }
    auto it = cache->entries.find(target_slot);
    if (it == cache->entries.end()) return false;

    StoredCacheRecord& rec = it->second;
    CachedHttpEntry& stored = rec.entry;
    std::unordered_set<std::string> replaced_names;
    for (const StoredHeader& nh : not_modified_headers) {
        const std::string nlo = ascii_lower(nh.name);
        if (nlo == "x-content-type-options" || nlo == "content-length" ||
            nlo == "transfer-encoding" || nlo == "connection") {
            continue;
        }
        replaced_names.insert(nlo);
    }
    std::erase_if(stored.headers, [&](const StoredHeader& oh) {
        return replaced_names.contains(ascii_lower(oh.name));
    });
    for (const StoredHeader& nh : not_modified_headers) {
        const std::string nlo = ascii_lower(nh.name);
        if (nlo == "x-content-type-options" || nlo == "content-length" ||
            nlo == "transfer-encoding" || nlo == "connection") {
            continue;
        }
        stored.headers.push_back(nh);
    }
    if (stored.nosniff && !find_header_ci(stored.headers, "x-content-type-options", nullptr)) {
        stored.headers.push_back(StoredHeader{"X-Content-Type-Options", "nosniff"});
    }
    const GravityClockPort* clk = (req_clock != nullptr) ? req_clock : cache->clock;
    const ParsedRfc9111CacheControl merged_cc =
        parse_cache_headers_meta(stored.headers, effective_now_epoch_sec(clk), stored);
    rec.has_swr = merged_cc.has_swr;
    rec.swr_sec = merged_cc.swr_sec;
    *out_merged = stored;

    /* RFC 9111 §3.2: if the 304 response forbids storage via no-store or Vary: *, evict entry. */
    std::vector<std::string> vary_check;
    bool vary_star = false;
    (void)collect_vary_fields(stored.headers, vary_check, vary_star);
    if (merged_cc.no_store || vary_star) {
        erase_cache_slot(cache, target_slot);
    } else if (const auto lit = cache->lru_pos.find(target_slot); lit != cache->lru_pos.end()) {
        cache->lru_order.splice(cache->lru_order.begin(), cache->lru_order, lit->second);
    }
    return true;
}

bool preflight_cache_lookup(const GravityPreflightCache* pcache,
                            const GravityOrigin* origin,
                            const GravityUrl* url,
                            GravityCredentialsMode credentials,
                            GravityHttpMethod method,
                            const std::vector<std::string>& unsafe_headers,
                            int64_t now_epoch_sec) noexcept {
    if (pcache == nullptr || origin == nullptr || url == nullptr) return false;
    auto it = pcache->entries.find(make_preflight_key(origin, url, credentials));
    if (it == pcache->entries.end()) return false;
    const PreflightEntry& pe = it->second;
    if (pe.expires_epoch_sec <= now_epoch_sec) return false;

    const char* m = "get";
    switch (method) {
        case GRAVITY_HTTP_GET: m = "get"; break;
        case GRAVITY_HTTP_HEAD: m = "head"; break;
        case GRAVITY_HTTP_POST: m = "post"; break;
        case GRAVITY_HTTP_PUT: m = "put"; break;
        case GRAVITY_HTTP_DELETE: m = "delete"; break;
        case GRAVITY_HTTP_OPTIONS: m = "options"; break;
        case GRAVITY_HTTP_PATCH: m = "patch"; break;
    }
    const bool is_safe_m = (method == GRAVITY_HTTP_GET || method == GRAVITY_HTTP_HEAD ||
                            method == GRAVITY_HTTP_POST);
    if (!is_safe_m && !pe.allow_all_methods &&
        std::find(pe.methods_lower.begin(), pe.methods_lower.end(), m) == pe.methods_lower.end()) {
        return false;
    }
    for (const std::string& h : unsafe_headers) {
        const std::string hlo = ascii_lower(h);
        /* WHATWG Fetch §4.9: '*' in Access-Control-Allow-Headers never covers Authorization. */
        const bool allowed_by_wild = pe.allow_all_headers && (hlo != "authorization");
        if (!allowed_by_wild &&
            std::find(pe.headers_lower.begin(), pe.headers_lower.end(), hlo) ==
                pe.headers_lower.end()) {
            return false;
        }
    }
    return true;
}

void preflight_cache_store(GravityPreflightCache* pcache,
                           const GravityOrigin* origin,
                           const GravityUrl* url,
                           GravityCredentialsMode credentials,
                           const std::vector<StoredHeader>& resp_headers,
                           int64_t ttl_sec,
                           int64_t now_epoch_sec) {
    if (pcache == nullptr || origin == nullptr || url == nullptr || ttl_sec <= 0) return;
    PreflightEntry pe;
    pe.expires_epoch_sec = now_epoch_sec + ttl_sec;

    auto split_toks = [](std::string_view src, std::vector<std::string>& dst, bool& has_star) {
        size_t pos = 0U;
        while (pos < src.size()) {
            const size_t c = src.find(',', pos);
            const std::string t = ascii_lower(trim_ws(
                c == std::string_view::npos ? src.substr(pos) : src.substr(pos, c - pos)));
            if (t == "*") has_star = true;
            else if (!t.empty()) dst.push_back(t);
            if (c == std::string_view::npos) break;
            pos = c + 1U;
        }
    };

    for (const StoredHeader& h : resp_headers) {
        const std::string nlo = ascii_lower(h.name);
        if (nlo == "access-control-allow-methods") {
            split_toks(h.value, pe.methods_lower, pe.allow_all_methods);
        } else if (nlo == "access-control-allow-headers") {
            split_toks(h.value, pe.headers_lower, pe.allow_all_headers);
        }
    }
    if (credentials == GRAVITY_CREDENTIALS_INCLUDE) {
        pe.allow_all_methods = false;
        pe.allow_all_headers = false;
    }
    const std::string key = make_preflight_key(origin, url, credentials);
    if (!pcache->entries.contains(key) &&
        pcache->entries.size() >= GRAVITY_NET_MAX_PREFLIGHT_CACHE_ENTRIES) {
        pcache->entries.erase(pcache->entries.begin());
    }
    pcache->entries[key] = std::move(pe);
}

} /* namespace gravity::net_internal */

extern "C" {

GravityCookieJar* gravity_net_cookie_jar_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCookieJar), alignof(GravityCookieJar));
    if (mem == nullptr) return nullptr;
    auto* jar = new (mem) GravityCookieJar();
    jar->allocator = alloc;
    jar->clock = gravity_default_clock_port();
    return jar;
}

void gravity_net_cookie_jar_destroy(GravityCookieJar* jar) {
    if (jar == nullptr) return;
    const GravityAllocator* alloc = jar->allocator;
    jar->~GravityCookieJar();
    gravity_free_aligned(alloc, jar, sizeof(GravityCookieJar), alignof(GravityCookieJar));
}

void gravity_net_cookie_jar_set_clock(GravityCookieJar* jar, const GravityClockPort* clock) {
    if (jar == nullptr) return;
    jar->clock = (clock != nullptr) ? clock : gravity_default_clock_port();
}

GravityStatus gravity_net_cookie_jar_set_from_header(GravityCookieJar* jar,
                                                     const GravityUrl* url,
                                                     const char* set_cookie_hdr,
                                                     size_t len,
                                                     bool is_http_api) {
    if (jar == nullptr || url == nullptr || set_cookie_hdr == nullptr || len == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const std::string_view sv(set_cookie_hdr, len);
    const size_t first_semi = sv.find(';');
    const std::string_view nv_part =
        (first_semi == std::string_view::npos) ? sv : sv.substr(0U, first_semi);
    const size_t eq = nv_part.find('=');
    if (eq == std::string_view::npos) return GRAVITY_ERR_SYNTAX;

    CookieEntry c;
    c.name = trim_ws(nv_part.substr(0U, eq));
    c.value = trim_ws(nv_part.substr(eq + 1U));
    if (c.name.empty()) return GRAVITY_ERR_SYNTAX;

    const GravityStrSpan sch = gravity_url_scheme(url);
    const GravityStrSpan hsp = gravity_url_hostname(url);
    const GravityStrSpan psp = gravity_url_pathname(url);
    const bool url_is_https =
        gravity_str_eq_ascii_ci(sch, {"https", 5U}) || gravity_str_eq_ascii_ci(sch, {"wss", 3U});

    c.domain = ascii_lower(std::string_view(hsp.data != nullptr ? hsp.data : "", hsp.length));
    c.path = default_cookie_path(std::string_view(psp.data != nullptr ? psp.data : "/", psp.length));
    c.host_only = true;

    const int64_t now = effective_now_epoch_sec(jar->clock);
    bool delete_cookie = false;
    bool has_max_age = false;

    size_t pos = (first_semi == std::string_view::npos) ? sv.size() : (first_semi + 1U);
    while (pos < sv.size()) {
        const size_t semi = sv.find(';', pos);
        const std::string attr =
            trim_ws(semi == std::string_view::npos ? sv.substr(pos) : sv.substr(pos, semi - pos));
        pos = (semi == std::string_view::npos) ? sv.size() : (semi + 1U);
        if (attr.empty()) continue;
        const size_t aeq = attr.find('=');
        const std::string ak = ascii_lower(trim_ws(aeq == std::string::npos ? attr : attr.substr(0U, aeq)));
        const std::string av =
            (aeq == std::string::npos) ? std::string{} : trim_ws(attr.substr(aeq + 1U));

        if (ak == "secure") {
            c.secure = true;
        } else if (ak == "httponly") {
            c.http_only = true;
        } else if (ak == "path" && !av.empty() && av[0] == '/') {
            c.path = av;
        } else if (ak == "domain" && !av.empty()) {
            std::string dom = ascii_lower(av);
            if (!dom.empty() && dom[0] == '.') dom.erase(dom.begin());
            const std::string req_host = ascii_lower(std::string_view(hsp.data, hsp.length));
            if (dom.empty() || !host_matches_cookie_domain(req_host, dom, false) ||
                gravity_net_is_public_suffix(dom.data(), dom.size())) {
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
            c.domain = dom;
            c.host_only = false;
        } else if (ak == "max-age" && !av.empty()) {
            /* RFC 6265 §5.2.2: optional leading '-' followed by 1+ ASCII digits; otherwise ignore. */
            const bool is_neg = (av[0] == '-');
            const std::string_view digits =
                is_neg ? std::string_view(av).substr(1U) : std::string_view(av);
            int64_t ma = 0;
            if (!digits.empty() && parse_delta_seconds_clamped(digits, ma)) {
                has_max_age = true;
                if (is_neg || ma <= 0) {
                    delete_cookie = true;
                    c.has_expiry = false;
                } else {
                    delete_cookie = false;
                    c.has_expiry = true;
                    c.expires_epoch_sec =
                        (now > std::numeric_limits<int64_t>::max() - ma)
                            ? std::numeric_limits<int64_t>::max()
                            : (now + ma);
                }
            }
        } else if (ak == "expires" && !av.empty() && !has_max_age) {
            int64_t exp_sec = 0;
            if (parse_http_date_sec(av, &exp_sec)) {
                if (exp_sec <= now) delete_cookie = true;
                else {
                    c.has_expiry = true;
                    c.expires_epoch_sec = exp_sec;
                }
            }
        } else if (ak == "samesite") {
            const std::string ss = ascii_lower(av);
            if (ss == "strict") c.same_site = GRAVITY_SAMESITE_STRICT;
            else if (ss == "lax") c.same_site = GRAVITY_SAMESITE_LAX;
            else if (ss == "none") c.same_site = GRAVITY_SAMESITE_NONE;
        }
    }

    if (c.http_only && !is_http_api) return GRAVITY_ERR_SECURITY_BLOCKED;
    if (c.same_site == GRAVITY_SAMESITE_NONE && !c.secure) return GRAVITY_ERR_SECURITY_BLOCKED;
    if (c.name.starts_with("__Secure-") && (!c.secure || !url_is_https)) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    if (c.name.starts_with("__Host-") &&
        (!c.secure || !url_is_https || !c.host_only || c.path != "/")) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }

    for (size_t i = 0U; i < jar->cookies.size();) {
        if (jar->cookies[i].name == c.name && jar->cookies[i].domain == c.domain &&
            jar->cookies[i].path == c.path) {
            if (jar->cookies[i].http_only && !is_http_api) return GRAVITY_ERR_SECURITY_BLOCKED;
            jar->cookies.erase(jar->cookies.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    if (!delete_cookie) {
        if (jar->cookies.size() >= GRAVITY_NET_MAX_COOKIES) {
            jar->cookies.erase(jar->cookies.begin());
        }
        jar->cookies.push_back(std::move(c));
    }
    return GRAVITY_OK;
}

GravityStatus gravity_net_cookie_jar_format_header_for_context(
    const GravityCookieJar* jar,
    const GravityUrl* url,
    const GravityOrigin* site_for_cookies,
    bool is_top_level_navigation,
    const GravityAllocator* allocator,
    GravityOwnedBuffer* out_header) {
    if (jar == nullptr || url == nullptr || out_header == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_header = GravityOwnedBuffer{};
    const GravityStrSpan sch = gravity_url_scheme(url);
    const GravityStrSpan hsp = gravity_url_hostname(url);
    const GravityStrSpan psp = gravity_url_pathname(url);
    const bool is_secure =
        gravity_str_eq_ascii_ci(sch, {"https", 5U}) || gravity_str_eq_ascii_ci(sch, {"wss", 3U});
    const std::string_view host(hsp.data != nullptr ? hsp.data : "", hsp.length);
    const std::string_view path(psp.data != nullptr ? psp.data : "/", psp.length);
    const int64_t now = effective_now_epoch_sec(jar->clock);
    const bool is_same_site = same_schemeful_site(url, site_for_cookies);

    std::vector<const CookieEntry*> matched;
    for (const CookieEntry& c : jar->cookies) {
        if (c.has_expiry && c.expires_epoch_sec <= now) continue;
        if (c.secure && !is_secure) continue;
        if (!host_matches_cookie_domain(host, c.domain, c.host_only)) continue;
        if (!path_matches_cookie(path, c.path)) continue;
        if (!is_same_site) {
            if (c.same_site == GRAVITY_SAMESITE_STRICT) continue;
            if ((c.same_site == GRAVITY_SAMESITE_LAX ||
                 c.same_site == GRAVITY_SAMESITE_LAX_DEFAULT) &&
                !is_top_level_navigation) {
                continue;
            }
        }
        matched.push_back(&c);
    }
    std::stable_sort(matched.begin(), matched.end(), [](const CookieEntry* a, const CookieEntry* b) {
        return a->path.size() > b->path.size();
    });

    std::string combined;
    for (const CookieEntry* cp : matched) {
        if (!combined.empty()) combined.append("; ");
        combined.append(cp->name);
        combined.push_back('=');
        combined.append(cp->value);
    }
    if (combined.empty()) return GRAVITY_OK;
    return make_owned_string(allocator, combined, out_header);
}

GravityStatus gravity_net_cookie_jar_format_header(const GravityCookieJar* jar,
                                                   const GravityUrl* url,
                                                   const GravityAllocator* allocator,
                                                   GravityOwnedBuffer* out_header) {
    return gravity_net_cookie_jar_format_header_for_context(jar, url, nullptr, true, allocator, out_header);
}

GravityHttpCache* gravity_net_http_cache_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHttpCache), alignof(GravityHttpCache));
    if (mem == nullptr) return nullptr;
    auto* cache = new (mem) GravityHttpCache();
    cache->allocator = alloc;
    cache->clock = gravity_default_clock_port();
    return cache;
}

void gravity_net_http_cache_destroy(GravityHttpCache* cache) {
    if (cache == nullptr) return;
    const GravityAllocator* alloc = cache->allocator;
    cache->~GravityHttpCache();
    gravity_free_aligned(alloc, cache, sizeof(GravityHttpCache), alignof(GravityHttpCache));
}

void gravity_net_http_cache_set_clock(GravityHttpCache* cache, const GravityClockPort* clock) {
    if (cache == nullptr) return;
    cache->clock = (clock != nullptr) ? clock : gravity_default_clock_port();
}

size_t gravity_net_http_cache_count(const GravityHttpCache* cache) {
    return cache != nullptr ? cache->entries.size() : 0U;
}

GravityPreflightCache* gravity_net_preflight_cache_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityPreflightCache), alignof(GravityPreflightCache));
    if (mem == nullptr) return nullptr;
    auto* pc = new (mem) GravityPreflightCache();
    pc->allocator = alloc;
    return pc;
}

void gravity_net_preflight_cache_destroy(GravityPreflightCache* cache) {
    if (cache == nullptr) return;
    const GravityAllocator* alloc = cache->allocator;
    cache->~GravityPreflightCache();
    gravity_free_aligned(alloc, cache, sizeof(GravityPreflightCache), alignof(GravityPreflightCache));
}

size_t gravity_net_preflight_cache_count(const GravityPreflightCache* cache) {
    return cache != nullptr ? cache->entries.size() : 0U;
}

GravityStorage* gravity_storage_create_memory(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityStorage), alignof(GravityStorage));
    if (mem == nullptr) return nullptr;
    auto* st = new (mem) GravityStorage();
    st->allocator = alloc;
    return st;
}

GravityStorage* gravity_storage_create_persistent(const char* file_path,
                                                  size_t path_len,
                                                  const GravityStorageConfig* config,
                                                  GravityStatus* out_status) {
    if (file_path == nullptr || path_len == 0U) {
        if (out_status != nullptr) *out_status = GRAVITY_ERR_INVALID_ARG;
        return nullptr;
    }
    const GravityAllocator* alloc = (config != nullptr && config->allocator != nullptr)
                                        ? config->allocator
                                        : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityStorage), alignof(GravityStorage));
    if (mem == nullptr) {
        if (out_status != nullptr) *out_status = GRAVITY_ERR_OOM;
        return nullptr;
    }
    auto* st = new (mem) GravityStorage();
    st->allocator = alloc;
    st->file_path.assign(file_path, path_len);
    if (config != nullptr) {
        st->quota_bytes =
            (config->quota_bytes > 0U) ? config->quota_bytes : GRAVITY_NET_DEFAULT_STORAGE_QUOTA_BYTES;
        st->on_change = config->on_change;
        st->on_change_ctx = config->on_change_ctx;
    }
    if (!load_storage_json(st)) {
        if (out_status != nullptr) *out_status = GRAVITY_ERR_IO;
        gravity_storage_destroy(st);
        return nullptr;
    }
    if (out_status != nullptr) *out_status = GRAVITY_OK;
    return st;
}

void gravity_storage_destroy(GravityStorage* storage) {
    if (storage == nullptr) return;
    const GravityAllocator* alloc = storage->allocator;
    storage->~GravityStorage();
    gravity_free_aligned(alloc, storage, sizeof(GravityStorage), alignof(GravityStorage));
}

GravityStoragePort gravity_storage_port(GravityStorage* storage) {
    GravityStoragePort port{};
    port.user_ctx = storage;
    port.get_item = [](const GravityOrigin* origin, const char* key, size_t key_len,
                       const GravityAllocator* allocator, GravityOwnedBuffer* out_val,
                       bool* out_found, void* ctx) -> GravityStatus {
        if (ctx == nullptr || out_val == nullptr || out_found == nullptr) return GRAVITY_ERR_INVALID_ARG;
        *out_found = false;
        *out_val = GravityOwnedBuffer{};
        if (origin != nullptr && origin->is_opaque) return GRAVITY_ERR_SECURITY_BLOCKED;
        auto* st = static_cast<GravityStorage*>(ctx);
        auto oit = st->origins.find(serialize_origin_key(origin));
        if (oit == st->origins.end()) return GRAVITY_OK;
        const std::string_view target(key != nullptr ? key : "", key_len);
        for (const auto& kv : oit->second.items) {
            if (kv.first == target) {
                *out_found = true;
                return make_owned_string(allocator, kv.second, out_val);
            }
        }
        return GRAVITY_OK;
    };
    port.set_item = [](const GravityOrigin* origin, const char* key, size_t key_len,
                       const char* val, size_t val_len, void* ctx) -> GravityStatus {
        if (ctx == nullptr) return GRAVITY_ERR_INVALID_ARG;
        if (origin != nullptr && origin->is_opaque) return GRAVITY_ERR_SECURITY_BLOCKED;
        auto* st = static_cast<GravityStorage*>(ctx);
        const std::string okey = serialize_origin_key(origin);
        OriginStorageKv& okv = st->origins[okey];
        const std::string k(key != nullptr ? key : "", key_len);
        const std::string v(val != nullptr ? val : "", val_len);

        std::string old_v;
        bool had_old = false;
        for (auto& kv : okv.items) {
            if (kv.first == k) {
                if (kv.second == v) return GRAVITY_OK; /* No-op */
                had_old = true;
                old_v = kv.second;
                const size_t next_used = okv.used_bytes - old_v.size() + v.size();
                if (next_used > st->quota_bytes) return GRAVITY_ERR_BUDGET_EXCEEDED;
                okv.used_bytes = next_used;
                kv.second = v;
                break;
            }
        }
        if (!had_old) {
            const size_t delta = k.size() + v.size();
            if (okv.used_bytes + delta > st->quota_bytes) return GRAVITY_ERR_BUDGET_EXCEEDED;
            okv.used_bytes += delta;
            okv.items.emplace_back(k, v);
        }
        const GravityStatus fst = flush_storage_json(st);
        if (st->on_change != nullptr) {
            st->on_change(origin, k.data(), k.size(), had_old ? old_v.data() : nullptr,
                          had_old ? old_v.size() : 0U, v.data(), v.size(), st->on_change_ctx);
        }
        return fst;
    };
    port.remove_item = [](const GravityOrigin* origin, const char* key, size_t key_len, void* ctx) {
        if (ctx == nullptr || (origin != nullptr && origin->is_opaque)) return;
        auto* st = static_cast<GravityStorage*>(ctx);
        auto oit = st->origins.find(serialize_origin_key(origin));
        if (oit == st->origins.end()) return;
        const std::string_view target(key != nullptr ? key : "", key_len);
        for (size_t i = 0U; i < oit->second.items.size(); ++i) {
            if (oit->second.items[i].first == target) {
                const std::string rk = oit->second.items[i].first;
                const std::string rv = oit->second.items[i].second;
                oit->second.used_bytes -= (rk.size() + rv.size());
                oit->second.items.erase(oit->second.items.begin() + static_cast<ptrdiff_t>(i));
                (void)flush_storage_json(st);
                if (st->on_change != nullptr) {
                    st->on_change(origin, rk.data(), rk.size(), rv.data(), rv.size(),
                                  nullptr, 0U, st->on_change_ctx);
                }
                break;
            }
        }
    };
    port.clear = [](const GravityOrigin* origin, void* ctx) -> GravityStatus {
        if (ctx == nullptr) return GRAVITY_ERR_INVALID_ARG;
        if (origin != nullptr && origin->is_opaque) return GRAVITY_ERR_SECURITY_BLOCKED;
        auto* st = static_cast<GravityStorage*>(ctx);
        auto oit = st->origins.find(serialize_origin_key(origin));
        if (oit == st->origins.end() || oit->second.items.empty()) return GRAVITY_OK;
        oit->second.items.clear();
        oit->second.used_bytes = 0U;
        const GravityStatus fst = flush_storage_json(st);
        if (st->on_change != nullptr) {
            st->on_change(origin, nullptr, 0U, nullptr, 0U, nullptr, 0U, st->on_change_ctx);
        }
        return fst;
    };
    port.length = [](const GravityOrigin* origin, void* ctx) -> size_t {
        if (ctx == nullptr || (origin != nullptr && origin->is_opaque)) return 0U;
        auto* st = static_cast<GravityStorage*>(ctx);
        auto oit = st->origins.find(serialize_origin_key(origin));
        return oit != st->origins.end() ? oit->second.items.size() : 0U;
    };
    port.key = [](const GravityOrigin* origin, size_t index, const GravityAllocator* alloc,
                  GravityOwnedBuffer* out_key, bool* out_found, void* ctx) -> GravityStatus {
        if (ctx == nullptr || out_key == nullptr || out_found == nullptr) return GRAVITY_ERR_INVALID_ARG;
        *out_found = false;
        *out_key = GravityOwnedBuffer{};
        if (origin != nullptr && origin->is_opaque) return GRAVITY_ERR_SECURITY_BLOCKED;
        auto* st = static_cast<GravityStorage*>(ctx);
        auto oit = st->origins.find(serialize_origin_key(origin));
        if (oit == st->origins.end() || index >= oit->second.items.size()) return GRAVITY_OK;
        *out_found = true;
        return make_owned_string(alloc, oit->second.items[index].first, out_key);
    };
    return port;
}

GravityMemoryIndexedDb* gravity_indexeddb_create_memory(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityMemoryIndexedDb),
                                      alignof(GravityMemoryIndexedDb));
    if (mem == nullptr) return nullptr;
    auto* idb = new (mem) GravityMemoryIndexedDb();
    idb->allocator = alloc;
    return idb;
}

void gravity_indexeddb_destroy(GravityMemoryIndexedDb* idb) {
    if (idb == nullptr) return;
    const GravityAllocator* alloc = idb->allocator;
    idb->~GravityMemoryIndexedDb();
    gravity_free_aligned(alloc, idb, sizeof(GravityMemoryIndexedDb),
                         alignof(GravityMemoryIndexedDb));
}

GravityIndexedDbPort gravity_indexeddb_memory_port(GravityMemoryIndexedDb* idb) {
    GravityIndexedDbPort port{};
    port.port_ctx = idb;
    port.open = [](const GravityOrigin* origin, const char* db_name, size_t db_name_len,
                   uint32_t, void** out_db, void* port_ctx) -> GravityStatus {
        if (port_ctx == nullptr || out_db == nullptr || db_name == nullptr || db_name_len == 0U) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        if (origin != nullptr && origin->is_opaque) return GRAVITY_ERR_SECURITY_BLOCKED;
        auto* root = static_cast<GravityMemoryIndexedDb*>(port_ctx);
        auto* h = new (std::nothrow) OpenMemoryDb();
        if (h == nullptr) return GRAVITY_ERR_OOM;
        h->root = root;
        h->db_key = serialize_origin_key(origin) + "|" + std::string(db_name, db_name_len);
        (void)root->databases[h->db_key];
        *out_db = h;
        return GRAVITY_OK;
    };
    port.close = [](void* db, void*) {
        delete static_cast<OpenMemoryDb*>(db);
    };
    port.put = [](void* db, const char* store_name, size_t store_len,
                  const char* key, size_t key_len,
                  const uint8_t* value, size_t value_len, void*) -> GravityStatus {
        if (db == nullptr || store_name == nullptr || store_len == 0U ||
            key == nullptr || key_len == 0U) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        auto* h = static_cast<OpenMemoryDb*>(db);
        std::vector<uint8_t> bytes;
        if (value != nullptr && value_len > 0U) bytes.assign(value, value + value_len);
        h->root->databases[h->db_key][std::string(store_name, store_len)]
                          [std::string(key, key_len)] = std::move(bytes);
        return GRAVITY_OK;
    };
    port.get = [](void* db, const char* store_name, size_t store_len,
                  const char* key, size_t key_len,
                  const GravityAllocator* alloc, GravityOwnedBuffer* out_val,
                  bool* out_found, void*) -> GravityStatus {
        if (db == nullptr || store_name == nullptr || key == nullptr ||
            out_val == nullptr || out_found == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        *out_found = false;
        *out_val = GravityOwnedBuffer{};
        auto* h = static_cast<OpenMemoryDb*>(db);
        auto dit = h->root->databases.find(h->db_key);
        if (dit == h->root->databases.end()) return GRAVITY_OK;
        auto sit = dit->second.find(std::string(store_name, store_len));
        if (sit == dit->second.end()) return GRAVITY_OK;
        auto kit = sit->second.find(std::string(key, key_len));
        if (kit == sit->second.end()) return GRAVITY_OK;
        *out_found = true;
        const GravityAllocator* eff = alloc != nullptr ? alloc : gravity_default_allocator();
        const size_t n = kit->second.size();
        auto* buf = static_cast<uint8_t*>(gravity_alloc_aligned(eff, n + 1U, alignof(uint8_t)));
        if (buf == nullptr) return GRAVITY_ERR_OOM;
        if (n > 0U) std::memcpy(buf, kit->second.data(), n);
        buf[n] = 0U;
        out_val->allocator = eff;
        out_val->data = buf;
        out_val->length = n;
        out_val->capacity = n + 1U;
        return GRAVITY_OK;
    };
    port.del = [](void* db, const char* store_name, size_t store_len,
                  const char* key, size_t key_len, void*) -> GravityStatus {
        if (db == nullptr || store_name == nullptr || key == nullptr) return GRAVITY_ERR_INVALID_ARG;
        auto* h = static_cast<OpenMemoryDb*>(db);
        auto dit = h->root->databases.find(h->db_key);
        if (dit == h->root->databases.end()) return GRAVITY_OK;
        auto sit = dit->second.find(std::string(store_name, store_len));
        if (sit != dit->second.end()) sit->second.erase(std::string(key, key_len));
        return GRAVITY_OK;
    };
    port.clear = [](void* db, const char* store_name, size_t store_len, void*) -> GravityStatus {
        if (db == nullptr || store_name == nullptr) return GRAVITY_ERR_INVALID_ARG;
        auto* h = static_cast<OpenMemoryDb*>(db);
        auto dit = h->root->databases.find(h->db_key);
        if (dit != h->root->databases.end()) dit->second[std::string(store_name, store_len)].clear();
        return GRAVITY_OK;
    };
    port.count = [](void* db, const char* store_name, size_t store_len, void*) -> size_t {
        if (db == nullptr || store_name == nullptr) return 0U;
        auto* h = static_cast<OpenMemoryDb*>(db);
        auto dit = h->root->databases.find(h->db_key);
        if (dit == h->root->databases.end()) return 0U;
        auto sit = dit->second.find(std::string(store_name, store_len));
        return sit != dit->second.end() ? sit->second.size() : 0U;
    };
    return port;
}

} /* extern "C" */
