#include "net_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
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

bool host_matches_cookie_domain(std::string_view host, std::string_view domain, bool host_only) {
    const std::string h = ascii_lower(host);
    const std::string d = ascii_lower(domain);
    if (host_only) return h == d;
    if (h == d) return true;
    return h.size() > d.size() && h.ends_with(d) && h[h.size() - d.size() - 1U] == '.';
}

bool path_matches_cookie(std::string_view req_path, std::string_view cookie_path) {
    if (cookie_path.empty() || cookie_path == "/") return true;
    if (!req_path.starts_with(cookie_path)) return false;
    return req_path.size() == cookie_path.size() || cookie_path.back() == '/' ||
           req_path[cookie_path.size()] == '/';
}

std::string default_cookie_path(std::string_view uri_path) {
    if (uri_path.empty() || uri_path[0] != '/') return "/";
    const size_t last_slash = uri_path.rfind('/');
    if (last_slash == 0U || last_slash == std::string_view::npos) return "/";
    return std::string(uri_path.substr(0U, last_slash));
}

struct CookieEntry {
    std::string name;
    std::string value;
    std::string domain;
    std::string path;
    bool host_only = true;
    bool secure = false;
    bool http_only = false;
};

} /* namespace */

struct GravityCookieJar {
    const GravityAllocator* allocator = nullptr;
    std::vector<CookieEntry> cookies;
};

struct GravityHttpCache {
    const GravityAllocator* allocator = nullptr;
    std::unordered_map<std::string, gravity::net_internal::CachedHttpEntry> entries;
};

struct GravityStorage {
    const GravityAllocator* allocator = nullptr;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> origins;
};

namespace gravity::net_internal {

bool cache_lookup(const GravityHttpCache* cache,
                  const GravityUrl* url,
                  const CachedHttpEntry** out_entry) noexcept {
    if (cache == nullptr || url == nullptr || out_entry == nullptr) return false;
    const GravityStrSpan href = gravity_url_href(url);
    const std::string key(href.data != nullptr ? href.data : "", href.length);
    auto it = cache->entries.find(key);
    if (it == cache->entries.end()) return false;
    *out_entry = &it->second;
    return true;
}

void cache_store_response(GravityHttpCache* cache,
                          const GravityUrl* url,
                          uint16_t status_code,
                          const std::vector<StoredHeader>& headers,
                          const std::vector<uint8_t>& body) {
    if (cache == nullptr || url == nullptr || status_code != GRAVITY_HTTP_STATUS_OK) return;
    bool no_store = false;
    bool no_cache = false;
    bool has_max_age_zero = false;
    std::string etag;

    for (const StoredHeader& h : headers) {
        const std::string k = ascii_lower(h.name);
        if (k == "cache-control") {
            const std::string v = ascii_lower(h.value);
            if (v.find("no-store") != std::string::npos) no_store = true;
            if (v.find("no-cache") != std::string::npos || v.find("must-revalidate") != std::string::npos) {
                no_cache = true;
            }
            if (v.find("max-age=0") != std::string::npos) has_max_age_zero = true;
        } else if (k == "etag") {
            etag = h.value;
        }
    }
    if (no_store) return;
    if (cache->entries.size() >= GRAVITY_NET_MAX_CACHE_ENTRIES) {
        cache->entries.erase(cache->entries.begin());
    }
    const GravityStrSpan href = gravity_url_href(url);
    const std::string key(href.data != nullptr ? href.data : "", href.length);
    CachedHttpEntry entry;
    entry.status_code = status_code;
    entry.headers = headers;
    entry.body = body;
    entry.etag = std::move(etag);
    entry.requires_revalidation = no_cache || has_max_age_zero;
    cache->entries[key] = std::move(entry);
}

} /* namespace gravity::net_internal */

namespace {

std::string serialize_origin_key(const GravityOrigin* origin) {
    if (origin == nullptr || origin->is_opaque) return "null";
    std::string key(origin->scheme.data, origin->scheme.length);
    key.append("://");
    key.append(origin->host.data, origin->host.length);
    key.push_back(':');
    key.append(std::to_string(origin->port));
    return key;
}

} /* namespace */

extern "C" {

GravityCookieJar* gravity_net_cookie_jar_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCookieJar), alignof(GravityCookieJar));
    if (mem == nullptr) return nullptr;
    auto* jar = new (mem) GravityCookieJar();
    jar->allocator = alloc;
    return jar;
}

void gravity_net_cookie_jar_destroy(GravityCookieJar* jar) {
    if (jar == nullptr) return;
    const GravityAllocator* alloc = jar->allocator;
    jar->~GravityCookieJar();
    gravity_free_aligned(alloc, jar, sizeof(GravityCookieJar), alignof(GravityCookieJar));
}

GravityStatus gravity_net_cookie_jar_set_from_header(GravityCookieJar* jar,
                                                     const GravityUrl* url,
                                                     const char* set_cookie_hdr,
                                                     size_t len,
                                                     bool is_http_api) {
    if (jar == nullptr || url == nullptr || (set_cookie_hdr == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const std::string_view raw(set_cookie_hdr != nullptr ? set_cookie_hdr : "", len);
    const size_t first_semi = raw.find(';');
    const std::string_view nv =
        first_semi == std::string_view::npos ? raw : raw.substr(0U, first_semi);
    const size_t eq = nv.find('=');
    if (eq == std::string_view::npos) return GRAVITY_ERR_SYNTAX;

    CookieEntry c;
    c.name = trim_ws(nv.substr(0U, eq));
    c.value = trim_ws(nv.substr(eq + 1U));
    if (c.name.empty()) return GRAVITY_ERR_SYNTAX;

    const GravityStrSpan hsp = gravity_url_hostname(url);
    c.domain.assign(hsp.data != nullptr ? hsp.data : "", hsp.length);
    c.domain = ascii_lower(c.domain);
    const GravityStrSpan psp = gravity_url_pathname(url);
    c.path = default_cookie_path(std::string_view(psp.data != nullptr ? psp.data : "/", psp.length));
    c.host_only = true;
    bool delete_cookie = false;

    size_t pos = (first_semi == std::string_view::npos) ? raw.size() : (first_semi + 1U);
    while (pos < raw.size()) {
        const size_t next = raw.find(';', pos);
        const std::string attr =
            trim_ws(raw.substr(pos, next == std::string_view::npos ? (raw.size() - pos) : (next - pos)));
        pos = (next == std::string_view::npos) ? raw.size() : (next + 1U);
        if (attr.empty()) continue;
        const size_t aeq = attr.find('=');
        const std::string ak = ascii_lower(trim_ws(aeq == std::string::npos ? attr : attr.substr(0U, aeq)));
        const std::string av =
            (aeq == std::string::npos) ? std::string{} : trim_ws(attr.substr(aeq + 1U));

        if (ak == "secure") c.secure = true;
        else if (ak == "httponly") c.http_only = true;
        else if (ak == "path" && !av.empty() && av[0] == '/') c.path = av;
        else if (ak == "domain" && !av.empty()) {
            std::string dom = ascii_lower(av);
            if (dom[0] == '.') dom.erase(dom.begin());
            const std::string req_host = ascii_lower(std::string_view(hsp.data, hsp.length));
            if (!host_matches_cookie_domain(req_host, dom, false)) {
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
            c.domain = dom;
            c.host_only = false;
        } else if (ak == "max-age" && !av.empty()) {
            const long ma = std::strtol(av.c_str(), nullptr, GRAVITY_RADIX_DECIMAL);
            if (ma <= 0) delete_cookie = true;
        }
    }

    if (c.http_only && !is_http_api) return GRAVITY_ERR_SECURITY_BLOCKED;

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

GravityStatus gravity_net_cookie_jar_format_header(const GravityCookieJar* jar,
                                                   const GravityUrl* url,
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

    std::string combined;
    for (const CookieEntry& c : jar->cookies) {
        if (c.secure && !is_secure) continue;
        if (!host_matches_cookie_domain(host, c.domain, c.host_only)) continue;
        if (!path_matches_cookie(path, c.path)) continue;
        if (!combined.empty()) combined.append("; ");
        combined.append(c.name);
        combined.push_back('=');
        combined.append(c.value);
    }
    if (combined.empty()) return GRAVITY_OK;

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    auto* mem = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, combined.size() + 1U, alignof(uint8_t)));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(mem, combined.data(), combined.size());
    mem[combined.size()] = '\0';
    out_header->allocator = alloc;
    out_header->data = mem;
    out_header->length = combined.size();
    out_header->capacity = combined.size() + 1U;
    return GRAVITY_OK;
}

GravityHttpCache* gravity_net_http_cache_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHttpCache), alignof(GravityHttpCache));
    if (mem == nullptr) return nullptr;
    auto* cache = new (mem) GravityHttpCache();
    cache->allocator = alloc;
    return cache;
}

void gravity_net_http_cache_destroy(GravityHttpCache* cache) {
    if (cache == nullptr) return;
    const GravityAllocator* alloc = cache->allocator;
    cache->~GravityHttpCache();
    gravity_free_aligned(alloc, cache, sizeof(GravityHttpCache), alignof(GravityHttpCache));
}

size_t gravity_net_http_cache_count(const GravityHttpCache* cache) {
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
        auto kit = oit->second.find(std::string(key != nullptr ? key : "", key_len));
        if (kit == oit->second.end()) return GRAVITY_OK;
        *out_found = true;
        const GravityAllocator* alloc =
            allocator != nullptr ? allocator : gravity_default_allocator();
        auto* mem = static_cast<uint8_t*>(
            gravity_alloc_aligned(alloc, kit->second.size() + 1U, alignof(uint8_t)));
        if (mem == nullptr) return GRAVITY_ERR_OOM;
        if (!kit->second.empty()) std::memcpy(mem, kit->second.data(), kit->second.size());
        mem[kit->second.size()] = '\0';
        out_val->allocator = alloc;
        out_val->data = mem;
        out_val->length = kit->second.size();
        out_val->capacity = kit->second.size() + 1U;
        return GRAVITY_OK;
    };
    port.set_item = [](const GravityOrigin* origin, const char* key, size_t key_len,
                       const char* val, size_t val_len, void* ctx) -> GravityStatus {
        if (ctx == nullptr) return GRAVITY_ERR_INVALID_ARG;
        if (origin != nullptr && origin->is_opaque) return GRAVITY_ERR_SECURITY_BLOCKED;
        auto* st = static_cast<GravityStorage*>(ctx);
        st->origins[serialize_origin_key(origin)][std::string(key != nullptr ? key : "", key_len)] =
            std::string(val != nullptr ? val : "", val_len);
        return GRAVITY_OK;
    };
    port.remove_item = [](const GravityOrigin* origin, const char* key, size_t key_len, void* ctx) {
        if (ctx == nullptr) return;
        auto* st = static_cast<GravityStorage*>(ctx);
        auto oit = st->origins.find(serialize_origin_key(origin));
        if (oit != st->origins.end()) {
            oit->second.erase(std::string(key != nullptr ? key : "", key_len));
        }
    };
    return port;
}

} /* extern "C" */
