#include "gravity/net/net.h"
#include "gravity/core/spec_constants.h"
#include "net_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

using gravity::net_internal::ascii_lower;
using gravity::net_internal::cache_lookup_match;
using gravity::net_internal::cache_merge_not_modified;
using gravity::net_internal::cache_store_response;
using gravity::net_internal::CachedHttpEntry;
using gravity::net_internal::contains_token_ci;
using gravity::net_internal::cors_allows_preflight_response;
using gravity::net_internal::effective_now_epoch_sec;
using gravity::net_internal::find_header_ci;
using gravity::net_internal::is_cors_safelisted_response_header;
using gravity::net_internal::preflight_cache_lookup;
using gravity::net_internal::preflight_cache_store;
using gravity::net_internal::StoredHeader;
using gravity::net_internal::trim_ws;

constexpr std::array<std::string_view, 20> kForbiddenHeaders = {{
    "accept-charset",
    "accept-encoding",
    "access-control-request-headers",
    "access-control-request-method",
    "connection",
    "content-length",
    "cookie",
    "cookie2",
    "date",
    "dnt",
    "expect",
    "host",
    "keep-alive",
    "origin",
    "referer",
    "set-cookie",
    "te",
    "trailer",
    "transfer-encoding",
    "upgrade"
}};

constexpr std::array<std::string_view, 3> kSafelistedHeaders = {{
    "accept",
    "accept-language",
    "content-language"
}};

/* WHATWG Fetch §2.2.2: maximum CORS-safelisted request-header value length (128 bytes). */
constexpr size_t kMaxCorsSafelistedValueBytes = 128U;
constexpr unsigned char kAsciiDel = 0x7FU;
constexpr uint16_t kHttpCacheInvalidateSentinel = 0U;
constexpr uint16_t kHttpStatusClientErrorMin = 400U;

bool is_unsafe_http_method(GravityHttpMethod m) noexcept {
    return m == GRAVITY_HTTP_POST || m == GRAVITY_HTTP_PUT ||
           m == GRAVITY_HTTP_DELETE || m == GRAVITY_HTTP_PATCH;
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

bool request_has_cache_control_no_store(const std::vector<StoredHeader>& headers) {
    for (const StoredHeader& h : headers) {
        if (ascii_lower(h.name) != "cache-control") continue;
        const std::string_view raw = h.value;
        size_t pos = 0U;
        while (pos < raw.size()) {
            const size_t comma = raw.find(',', pos);
            const std::string tok = ascii_lower(trim_ws(
                comma == std::string_view::npos ? raw.substr(pos) : raw.substr(pos, comma - pos)));
            if (tok == "no-store") return true;
            if (comma == std::string_view::npos) break;
            pos = comma + 1U;
        }
    }
    return false;
}

bool has_cors_unsafe_ctrl_byte(std::string_view val) noexcept {
    for (unsigned char c : val) {
        if ((c < static_cast<unsigned char>(GRAVITY_UNICODE_SPACE) &&
             c != static_cast<unsigned char>(GRAVITY_UNICODE_TAB)) ||
            c == kAsciiDel) {
            return true;
        }
    }
    return false;
}

bool is_http_token_char(unsigned char c) noexcept {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'':
        case '*': case '+': case '-': case '.': case '^': case '_':
        case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool is_valid_header_name(std::string_view name) noexcept {
    if (name.empty()) return false;
    for (unsigned char c : name) {
        if (!is_http_token_char(c)) return false;
    }
    return true;
}

bool is_valid_header_value(std::string_view val) noexcept {
    for (unsigned char c : val) {
        if (c == '\0' || c == '\r' || c == '\n') return false;
    }
    return true;
}

bool starts_with_bytes(const uint8_t* data, size_t len, std::string_view magic) noexcept {
    if (data == nullptr || len < magic.size()) return false;
    return std::memcmp(data, magic.data(), magic.size()) == 0;
}

bool starts_with_ci(const uint8_t* data, size_t len, std::string_view pat) noexcept {
    if (data == nullptr) return false;
    size_t i = 0U;
    while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
    if (len - i < pat.size()) return false;
    for (size_t k = 0U; k < pat.size(); ++k) {
        const char ca = static_cast<char>(data[i + k]);
        const char cb = pat[k];
        if (ca != cb && ((ca | 0x20) != (cb | 0x20) || !((ca >= 'A' && ca <= 'Z') || (ca >= 'a' && ca <= 'z')))) {
            return false;
        }
    }
    return true;
}

const char* method_cstr(GravityHttpMethod m) noexcept {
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

const char* status_text_for_code(uint16_t status) noexcept {
    switch (status) {
        case 200U: return "OK";
        case 201U: return "Created";
        case 204U: return "No Content";
        case 206U: return "Partial Content";
        case 301U: return "Moved Permanently";
        case 302U: return "Found";
        case 303U: return "See Other";
        case 304U: return "Not Modified";
        case 307U: return "Temporary Redirect";
        case 308U: return "Permanent Redirect";
        case 400U: return "Bad Request";
        case 401U: return "Unauthorized";
        case 403U: return "Forbidden";
        case 404U: return "Not Found";
        case 405U: return "Method Not Allowed";
        case 500U: return "Internal Server Error";
        default: return "";
    }
}

std::string serialize_origin_header(const GravityOrigin& orig) {
    if (orig.is_opaque) return "null";
    const std::string sch = ascii_lower(std::string_view(orig.scheme.data, orig.scheme.length));
    std::string out = sch + "://";
    out.append(orig.host.data, orig.host.length);
    uint16_t def_p = GRAVITY_URL_DEFAULT_PORT_NONE;
    if (sch == "http" || sch == "ws") def_p = GRAVITY_URL_HTTP_PORT;
    else if (sch == "https" || sch == "wss") def_p = GRAVITY_URL_HTTPS_PORT;
    else if (sch == "ftp") def_p = GRAVITY_URL_FTP_PORT;
    if (orig.port != def_p) {
        out.push_back(':');
        out.append(std::to_string(orig.port));
    }
    return out;
}

bool is_redirect_status(uint16_t status) noexcept {
    return status == GRAVITY_HTTP_STATUS_MOVED_PERMANENTLY ||
           status == GRAVITY_HTTP_STATUS_FOUND ||
           status == GRAVITY_HTTP_STATUS_SEE_OTHER ||
           status == GRAVITY_HTTP_STATUS_TEMPORARY_REDIRECT ||
           status == GRAVITY_HTTP_STATUS_PERMANENT_REDIRECT;
}

std::vector<std::string> collect_cors_unsafe_headers(const std::vector<StoredHeader>& headers) {
    std::vector<std::string> unsafe;
    for (const StoredHeader& h : headers) {
        const std::string lo = ascii_lower(h.name);
        if (lo == "content-type") {
            const bool val_bad = h.value.size() > kMaxCorsSafelistedValueBytes ||
                                 has_cors_unsafe_ctrl_byte(h.value);
            const std::string ct = ascii_lower(trim_ws(h.value));
            const size_t semi = ct.find(';');
            const std::string essence = trim_ws(semi == std::string::npos ? ct : ct.substr(0U, semi));
            if (val_bad ||
                (essence != "application/x-www-form-urlencoded" &&
                 essence != "multipart/form-data" && essence != "text/plain")) {
                unsafe.push_back(lo);
            }
            continue;
        }
        bool safe = false;
        for (const std::string_view s : kSafelistedHeaders) {
            if (lo == s) {
                safe = h.value.size() <= kMaxCorsSafelistedValueBytes &&
                       !has_cors_unsafe_ctrl_byte(h.value);
                break;
            }
        }
        if (!safe) unsafe.push_back(lo);
    }
    std::sort(unsafe.begin(), unsafe.end());
    unsafe.erase(std::unique(unsafe.begin(), unsafe.end()), unsafe.end());
    return unsafe;
}

std::vector<StoredHeader> filter_cors_exposed_headers(const std::vector<StoredHeader>& raw,
                                                      GravityCredentialsMode credentials) {
    std::string aceh;
    (void)collect_combined_header_ci(raw, "access-control-expose-headers", &aceh);
    const bool wildcard = (credentials != GRAVITY_CREDENTIALS_INCLUDE && contains_token_ci(aceh, "*"));

    std::vector<StoredHeader> filtered;
    filtered.reserve(raw.size());
    for (const StoredHeader& h : raw) {
        const std::string lo = ascii_lower(h.name);
        if (is_cors_safelisted_response_header(lo) || wildcard || contains_token_ci(aceh, lo)) {
            filtered.push_back(h);
        }
    }
    return filtered;
}

GravityUrl* clone_url(const GravityUrl* src, const GravityAllocator* alloc) {
    if (src == nullptr) return nullptr;
    const GravityStrSpan sp = gravity_url_href(src);
    GravityUrl* out = nullptr;
    if (gravity_url_parse(sp.data, sp.length, nullptr, alloc, &out) != GRAVITY_OK) {
        return nullptr;
    }
    return out;
}

} /* namespace */

struct GravityHttpRequest {
    const GravityAllocator* allocator = nullptr;
    GravityHttpMethod method = GRAVITY_HTTP_GET;
    GravityUrl* url = nullptr;
    GravityFetchMode mode = GRAVITY_FETCH_MODE_SAME_ORIGIN;
    GravityCredentialsMode credentials = GRAVITY_CREDENTIALS_SAME_ORIGIN;
    GravityRedirectMode redirect_mode = GRAVITY_REDIRECT_FOLLOW;
    GravityReferrerPolicy referrer_policy = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    size_t max_redirects = GRAVITY_NET_MAX_REDIRECTS;
    GravityCookieJar* cookies = nullptr;
    GravityHttpCache* cache = nullptr;
    GravityPreflightCache* preflight_cache = nullptr;
    const GravityHstsStore* hsts = nullptr;
    const GravityClockPort* clock = nullptr;
    bool block_mixed_content = false;
    bool internal_subresource = false;
    bool has_request_origin = false;
    std::string origin_scheme;
    std::string origin_host;
    GravityOrigin request_origin{};
    GravityUrl* referrer_url = nullptr;
    std::vector<StoredHeader> headers;
    std::vector<uint8_t> body;
    std::string integrity;
};

struct GravityHttpResponse {
    const GravityAllocator* allocator = nullptr;
    GravityResponseType response_type = GRAVITY_RESPONSE_BASIC;
    GravityUrl* url = nullptr;
    bool redirected = false;
    uint16_t status_code = 0U;
    std::vector<StoredHeader> headers;
    std::vector<uint8_t> body;
    std::string sniffed_mime;
};

struct MemoryEntry {
    uint16_t status = GRAVITY_HTTP_STATUS_OK;
    std::vector<StoredHeader> headers;
    std::vector<uint8_t> body;
};

struct GravityMemoryTransport {
    const GravityAllocator* allocator = nullptr;
    std::unordered_map<std::string, MemoryEntry> routes;
};

struct GravitySseParser {
    const GravityAllocator* allocator = nullptr;
    GravitySseEventCallback callback = nullptr;
    void* user_ctx = nullptr;
    bool stripped_bom = false;
    bool pending_cr = false;
    bool has_data = false;
    std::string line_buf;
    std::string event_type = "message";
    std::string data_buf;
    std::string last_event_id;
    int64_t retry_ms = -1;
};

namespace {

GravityStatus memory_execute(const GravityTransportRequest* req,
                             GravityTransportResponse* out_resp,
                             void* user_ctx) {
    if (req == nullptr || out_resp == nullptr || user_ctx == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const auto* mt = static_cast<const GravityMemoryTransport*>(user_ctx);
    const GravityStrSpan href = gravity_url_href(req->url);
    const std::string key(href.data != nullptr ? href.data : "", href.length);

    auto it = mt->routes.find(key);
    if (it == mt->routes.end()) {
        out_resp->status_code = GRAVITY_HTTP_STATUS_NOT_FOUND;
        out_resp->headers = nullptr;
        out_resp->header_count = 0U;
        out_resp->body = nullptr;
        out_resp->body_len = 0U;
        out_resp->release = nullptr;
        return GRAVITY_OK;
    }

    struct MemReleaseCtx {
        std::vector<StoredHeader> storage;
        std::vector<GravityHttpHeaderView> views;
        std::vector<uint8_t> body;
    };
    auto* rctx = new (std::nothrow) MemReleaseCtx();
    if (rctx == nullptr) return GRAVITY_ERR_OOM;

    rctx->storage = it->second.headers;
    rctx->views.reserve(rctx->storage.size());
    for (const StoredHeader& sh : rctx->storage) {
        rctx->views.push_back(GravityHttpHeaderView{
            GravityStrSpan{sh.name.data(), sh.name.size()},
            GravityStrSpan{sh.value.data(), sh.value.size()},
        });
    }
    rctx->body = it->second.body;

    out_resp->status_code = it->second.status;
    out_resp->headers = rctx->views.data();
    out_resp->header_count = rctx->views.size();
    out_resp->body = rctx->body.data();
    out_resp->body_len = rctx->body.size();
    out_resp->release_ctx = rctx;
    out_resp->release = [](GravityTransportResponse* r, void* ctx) {
        (void)r;
        delete static_cast<MemReleaseCtx*>(ctx);
    };
    return GRAVITY_OK;
}

GravityStatus fetch_execute_core(const GravityHttpRequest* req,
                                 const GravityTransportPort* transport,
                                 const GravityHttpStreamCallbacks* stream_cbs,
                                 const GravityAllocator* allocator,
                                 GravityHttpResponse** out_resp) {
    if (req == nullptr || transport == nullptr ||
        (transport->execute == nullptr && transport->execute_stream == nullptr) ||
        out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_resp = nullptr;
    if (gravity_net_is_forbidden_method(method_cstr(req->method), std::strlen(method_cstr(req->method)))) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    GravityUrl* cur_url = clone_url(req->url, alloc);
    if (cur_url == nullptr) return GRAVITY_ERR_OOM;

    GravityHttpMethod cur_method = req->method;
    std::vector<StoredHeader> cur_headers = req->headers;
    std::vector<uint8_t> cur_body = req->body;
    bool tainted_origin = false;
    bool was_redirected = false;
    const size_t max_redir = req->max_redirects;

    void* rmem = gravity_alloc_aligned(alloc, sizeof(GravityHttpResponse), alignof(GravityHttpResponse));
    if (rmem == nullptr) {
        gravity_url_destroy(cur_url);
        return GRAVITY_ERR_OOM;
    }
    auto* resp = new (rmem) GravityHttpResponse();
    resp->allocator = alloc;

    for (size_t hop = 0U; hop <= max_redir; ++hop) {
        if (req->hsts != nullptr && gravity_net_hsts_should_upgrade(req->hsts, cur_url)) {
            (void)gravity_url_set_protocol(cur_url, "https", 5U);
        }
        if (req->block_mixed_content && req->has_request_origin) {
            GravityUrl* origin_u = nullptr;
            const std::string o_str = serialize_origin_header(req->request_origin) + "/";
            if (!req->request_origin.is_opaque &&
                gravity_url_parse(o_str.data(), o_str.size(), nullptr, alloc, &origin_u) == GRAVITY_OK) {
                const bool mixed = gravity_net_is_mixed_content(origin_u, cur_url);
                gravity_url_destroy(origin_u);
                if (mixed) {
                    gravity_net_response_destroy(resp);
                    gravity_url_destroy(cur_url);
                    return GRAVITY_ERR_SECURITY_BLOCKED;
                }
            }
        }

        const GravityOrigin target_origin = gravity_url_origin(cur_url);
        const bool is_cross_origin =
            tainted_origin ||
            (req->has_request_origin && !gravity_origin_same(&req->request_origin, &target_origin));
        const GravityOrigin effective_origin =
            tainted_origin ? GravityOrigin{{}, {}, 0U, true} : req->request_origin;

        const bool is_same_origin_http_safe =
            req->has_request_origin && !is_cross_origin;
        const std::vector<std::string> unsafe_hdrs = collect_cors_unsafe_headers(cur_headers);
        const bool need_preflight =
            (cur_method != GRAVITY_HTTP_GET && cur_method != GRAVITY_HTTP_HEAD &&
             cur_method != GRAVITY_HTTP_POST) ||
            !unsafe_hdrs.empty();

        /* 1. CORS Preflight OPTIONS */
        if (req->mode == GRAVITY_FETCH_MODE_CORS && is_cross_origin && need_preflight) {
            const int64_t now_sec = effective_now_epoch_sec(req->clock);
            const bool cached_pf =
                preflight_cache_lookup(req->preflight_cache, &effective_origin, cur_url,
                                       req->credentials, cur_method, unsafe_hdrs, now_sec);
            if (!cached_pf) {
                if (transport->execute == nullptr) {
                    gravity_net_response_destroy(resp);
                    gravity_url_destroy(cur_url);
                    return GRAVITY_ERR_INVALID_STATE;
                }
                std::vector<StoredHeader> pf_hdrs;
                const std::string origin_hdr =
                    req->has_request_origin ? serialize_origin_header(effective_origin) : std::string("null");
                pf_hdrs.push_back(StoredHeader{"Origin", origin_hdr});
                pf_hdrs.push_back(StoredHeader{"Access-Control-Request-Method", method_cstr(cur_method)});
                if (!unsafe_hdrs.empty()) {
                    std::string joined;
                    for (size_t i = 0U; i < unsafe_hdrs.size(); ++i) {
                        if (i > 0U) joined.append(", ");
                        joined.append(unsafe_hdrs[i]);
                    }
                    pf_hdrs.push_back(StoredHeader{"Access-Control-Request-Headers", std::move(joined)});
                }
                std::vector<GravityHttpHeaderView> pf_views;
                pf_views.reserve(pf_hdrs.size());
                for (const StoredHeader& h : pf_hdrs) {
                    pf_views.push_back(GravityHttpHeaderView{
                        GravityStrSpan{h.name.data(), h.name.size()},
                        GravityStrSpan{h.value.data(), h.value.size()}});
                }

                GravityTransportRequest preflight{};
                preflight.method = GRAVITY_HTTP_OPTIONS;
                preflight.url = cur_url;
                preflight.headers = pf_views.data();
                preflight.header_count = pf_views.size();

                GravityTransportResponse pf_resp{};
                const GravityStatus pf_st =
                    transport->execute(&preflight, &pf_resp, transport->user_ctx);
                std::vector<StoredHeader> pf_resp_hdrs;
                for (size_t i = 0U; i < pf_resp.header_count; ++i) {
                    pf_resp_hdrs.push_back(StoredHeader{
                        std::string(pf_resp.headers[i].name.data, pf_resp.headers[i].name.length),
                        std::string(pf_resp.headers[i].value.data, pf_resp.headers[i].value.length)});
                }
                const uint16_t pf_status = pf_resp.status_code;
                if (pf_resp.release != nullptr) pf_resp.release(&pf_resp, pf_resp.release_ctx);

                int64_t pf_max_age = 0;
                if (pf_st != GRAVITY_OK ||
                    !cors_allows_preflight_response(&effective_origin, cur_url, req->credentials,
                                                    cur_method, unsafe_hdrs, pf_status,
                                                    pf_resp_hdrs, &pf_max_age)) {
                    gravity_net_response_destroy(resp);
                    gravity_url_destroy(cur_url);
                    return GRAVITY_ERR_SECURITY_BLOCKED;
                }
                if (req->preflight_cache != nullptr && pf_max_age > 0) {
                    preflight_cache_store(req->preflight_cache, &effective_origin, cur_url,
                                          req->credentials, pf_resp_hdrs, pf_max_age, now_sec);
                }
            }
        }

        /* 2. HTTP Cache lookup & conditional headers (include Origin for RFC 9111 Vary: Origin) */
        const bool will_send_origin =
            req->has_request_origin &&
            (is_cross_origin || (cur_method != GRAVITY_HTTP_GET && cur_method != GRAVITY_HTTP_HEAD));
        std::vector<StoredHeader> cache_req_headers = cur_headers;
        if (will_send_origin) {
            cache_req_headers.push_back(StoredHeader{"Origin", serialize_origin_header(effective_origin)});
        }
        const bool req_no_store = request_has_cache_control_no_store(cur_headers);

        const CachedHttpEntry* cached_hit = nullptr;
        bool needs_reval = false;
        if (req->cache != nullptr && !req_no_store &&
            (cur_method == GRAVITY_HTTP_GET || cur_method == GRAVITY_HTTP_HEAD) &&
            cache_lookup_match(req->cache, cur_url, cache_req_headers, req->clock, &cached_hit,
                               &needs_reval) &&
            cached_hit != nullptr && !needs_reval) {
            /* WHATWG Fetch §4.9: cross-origin CORS cache hits MUST still pass CORS origin check. */
            if (req->mode == GRAVITY_FETCH_MODE_CORS && is_cross_origin) {
                std::string acao, acac;
                (void)collect_combined_header_ci(cached_hit->headers, "access-control-allow-origin", &acao);
                (void)collect_combined_header_ci(cached_hit->headers, "access-control-allow-credentials", &acac);
                if (gravity_net_validate_cors(&effective_origin, cur_url, req->credentials,
                                              acao.data(), acao.size(), acac.data(),
                                              acac.size()) != GRAVITY_OK) {
                    gravity_net_response_destroy(resp);
                    gravity_url_destroy(cur_url);
                    return GRAVITY_ERR_SECURITY_BLOCKED;
                }
            }
            resp->url = cur_url;
            resp->redirected = was_redirected;
            resp->status_code = cached_hit->status_code;
            resp->headers = cached_hit->headers;
            resp->body = cached_hit->body;

            if (req->mode == GRAVITY_FETCH_MODE_NO_CORS && is_cross_origin &&
            !req->internal_subresource) {
                resp->response_type = GRAVITY_RESPONSE_OPAQUE;
                resp->status_code = 0U;
                resp->headers.clear();
                resp->body.clear();
                resp->sniffed_mime.clear();
            } else {
                if (req->mode == GRAVITY_FETCH_MODE_CORS && is_cross_origin) {
                    resp->response_type = GRAVITY_RESPONSE_CORS;
                    resp->headers = filter_cors_exposed_headers(cached_hit->headers, req->credentials);
                }
                std::string ct;
                (void)find_header_ci(cached_hit->headers, "content-type", &ct);
                const GravityStrSpan sniff = gravity_net_sniff_mime(
                    ct.data(), ct.size(), cached_hit->nosniff, resp->body.data(), resp->body.size());
                resp->sniffed_mime.assign(sniff.data, sniff.length);
            }
            if (stream_cbs != nullptr && resp->response_type != GRAVITY_RESPONSE_OPAQUE) {
                if (stream_cbs->on_headers != nullptr) {
                    std::vector<GravityHttpHeaderView> hvs;
                    for (const auto& h : resp->headers) {
                        hvs.push_back({GravityStrSpan{h.name.data(), h.name.size()},
                                       GravityStrSpan{h.value.data(), h.value.size()}});
                    }
                    stream_cbs->on_headers(resp->status_code, hvs.data(), hvs.size(), stream_cbs->user_ctx);
                }
                if (stream_cbs->on_chunk != nullptr && !resp->body.empty()) {
                    const GravityStatus cst = stream_cbs->on_chunk(resp->body.data(), resp->body.size(), stream_cbs->user_ctx);
                    if (cst != GRAVITY_OK) {
                        gravity_net_response_destroy(resp);
                        return cst;
                    }
                }
            }
            if (!req->integrity.empty()) {
                if (resp->response_type == GRAVITY_RESPONSE_OPAQUE ||
                    !gravity_net_verify_integrity(req->integrity.data(), req->integrity.size(),
                                                  resp->body.data(), resp->body.size())) {
                    gravity_net_response_destroy(resp);
                    return GRAVITY_ERR_SECURITY_BLOCKED;
                }
            }
            *out_resp = resp;
            return GRAVITY_OK;
        }

        /* 3. Assemble wire headers (Cookie, Origin, Referer, Conditional validators) */
        std::vector<StoredHeader> wire_headers = cur_headers;
        if (needs_reval && cached_hit != nullptr) {
            if (!cached_hit->etag.empty()) {
                wire_headers.push_back(StoredHeader{"If-None-Match", cached_hit->etag});
            }
            if (!cached_hit->last_modified.empty()) {
                wire_headers.push_back(StoredHeader{"If-Modified-Since", cached_hit->last_modified});
            }
        }
        const bool send_creds = (req->credentials == GRAVITY_CREDENTIALS_INCLUDE) ||
                                (req->credentials == GRAVITY_CREDENTIALS_SAME_ORIGIN &&
                                 (!req->has_request_origin || is_same_origin_http_safe));
        if (req->cookies != nullptr && send_creds) {
            GravityOwnedBuffer cookie_hdr{};
            const GravityOrigin* sfc = req->has_request_origin ? &effective_origin : nullptr;
            const bool is_nav = (req->mode == GRAVITY_FETCH_MODE_NAVIGATE);
            if (gravity_net_cookie_jar_format_header_for_context(
                    req->cookies, cur_url, sfc, is_nav, alloc, &cookie_hdr) == GRAVITY_OK &&
                cookie_hdr.length > 0U) {
                wire_headers.push_back(StoredHeader{
                    "Cookie", std::string(reinterpret_cast<const char*>(cookie_hdr.data),
                                          cookie_hdr.length)});
            }
            gravity_owned_buffer_free(&cookie_hdr);
        }
        if (req->has_request_origin &&
            (is_cross_origin || (cur_method != GRAVITY_HTTP_GET && cur_method != GRAVITY_HTTP_HEAD))) {
            wire_headers.push_back(StoredHeader{"Origin", serialize_origin_header(effective_origin)});
        }
        if (req->referrer_url != nullptr && req->referrer_policy != GRAVITY_REFERRER_NO_REFERRER) {
            GravityOwnedBuffer ref_buf{};
            if (gravity_net_format_referrer(req->referrer_policy, req->referrer_url, cur_url, alloc,
                                            &ref_buf) == GRAVITY_OK &&
                ref_buf.length > 0U) {
                wire_headers.push_back(StoredHeader{
                    "Referer", std::string(reinterpret_cast<const char*>(ref_buf.data),
                                           ref_buf.length)});
            }
            gravity_owned_buffer_free(&ref_buf);
        }

        std::vector<GravityHttpHeaderView> wire_views;
        wire_views.reserve(wire_headers.size());
        for (const StoredHeader& h : wire_headers) {
            wire_views.push_back(GravityHttpHeaderView{
                GravityStrSpan{h.name.data(), h.name.size()},
                GravityStrSpan{h.value.data(), h.value.size()}});
        }

        GravityTransportRequest treq{};
        treq.method = cur_method;
        treq.url = cur_url;
        treq.headers = wire_views.data();
        treq.header_count = wire_views.size();
        treq.body = cur_body.empty() ? nullptr : cur_body.data();
        treq.body_len = cur_body.size();

        uint16_t raw_status = 0U;
        std::vector<StoredHeader> raw_hdrs;
        std::vector<uint8_t> raw_body;

        const bool use_live_stream =
            (stream_cbs != nullptr && transport->execute_stream != nullptr && req->integrity.empty());
        if (use_live_stream) {
            struct StreamCollector {
                uint16_t status = 0U;
                std::vector<StoredHeader> hdrs;
                std::vector<uint8_t> body;
                const GravityHttpStreamCallbacks* client = nullptr;
                GravityFetchMode mode = GRAVITY_FETCH_MODE_SAME_ORIGIN;
                GravityCredentialsMode creds = GRAVITY_CREDENTIALS_SAME_ORIGIN;
                bool cross_origin = false;
                const GravityOrigin* eff_origin = nullptr;
                const GravityUrl* target_url = nullptr;
                bool cors_blocked = false;
                bool is_redir = false;
                bool is_304 = false;
            } sc{};
            sc.client = stream_cbs;
            sc.mode = req->mode;
            sc.creds = req->credentials;
            sc.cross_origin = is_cross_origin;
            sc.eff_origin = &effective_origin;
            sc.target_url = cur_url;

            GravityHttpStreamCallbacks port_cbs{};
            port_cbs.user_ctx = &sc;
            port_cbs.on_headers = [](uint16_t status_code, const GravityHttpHeaderView* hdrs,
                                     size_t count, void* ctx) {
                auto* s = static_cast<StreamCollector*>(ctx);
                s->status = status_code;
                s->hdrs.reserve(count);
                for (size_t i = 0U; i < count; ++i) {
                    s->hdrs.push_back(StoredHeader{
                        std::string(hdrs[i].name.data, hdrs[i].name.length),
                        std::string(hdrs[i].value.data, hdrs[i].value.length)});
                }
                s->is_redir = is_redirect_status(status_code);
                s->is_304 = (status_code == GRAVITY_HTTP_STATUS_NOT_MODIFIED);
                if (!s->is_redir && !s->is_304 && s->mode == GRAVITY_FETCH_MODE_CORS && s->cross_origin) {
                    std::string acao, acac;
                    (void)collect_combined_header_ci(s->hdrs, "access-control-allow-origin", &acao);
                    (void)collect_combined_header_ci(s->hdrs, "access-control-allow-credentials", &acac);
                    if (gravity_net_validate_cors(s->eff_origin, s->target_url, s->creds,
                                                  acao.data(), acao.size(), acac.data(),
                                                  acac.size()) != GRAVITY_OK) {
                        s->cors_blocked = true;
                        return;
                    }
                }
                if (!s->is_redir && !s->is_304 &&
                    !(s->mode == GRAVITY_FETCH_MODE_NO_CORS && s->cross_origin) &&
                    s->client->on_headers != nullptr) {
                    if (s->mode == GRAVITY_FETCH_MODE_CORS && s->cross_origin) {
                        const std::vector<StoredHeader> exp =
                            filter_cors_exposed_headers(s->hdrs, s->creds);
                        std::vector<GravityHttpHeaderView> evs;
                        for (const auto& h : exp) {
                            evs.push_back({GravityStrSpan{h.name.data(), h.name.size()},
                                           GravityStrSpan{h.value.data(), h.value.size()}});
                        }
                        s->client->on_headers(status_code, evs.data(), evs.size(), s->client->user_ctx);
                    } else {
                        s->client->on_headers(status_code, hdrs, count, s->client->user_ctx);
                    }
                }
            };
            port_cbs.on_chunk = [](const uint8_t* bytes, size_t len, void* ctx) -> GravityStatus {
                auto* s = static_cast<StreamCollector*>(ctx);
                if (s->cors_blocked) return GRAVITY_ERR_SECURITY_BLOCKED;
                if (s->is_redir || s->is_304) return GRAVITY_OK;
                if (bytes != nullptr && len > 0U) {
                    s->body.insert(s->body.end(), bytes, bytes + len);
                    if (!(s->mode == GRAVITY_FETCH_MODE_NO_CORS && s->cross_origin) &&
                        s->client->on_chunk != nullptr) {
                        return s->client->on_chunk(bytes, len, s->client->user_ctx);
                    }
                }
                return GRAVITY_OK;
            };

            const GravityStatus st =
                transport->execute_stream(&treq, &port_cbs, transport->user_ctx);
            if (sc.cors_blocked) {
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
            if (st != GRAVITY_OK) {
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return st;
            }
            raw_status = sc.status;
            raw_hdrs = std::move(sc.hdrs);
            raw_body = std::move(sc.body);
        } else {
            GravityTransportResponse tresp{};
            const GravityStatus tst =
                transport->execute(&treq, &tresp, transport->user_ctx);
            if (tst != GRAVITY_OK) {
                if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return tst;
            }
            raw_status = tresp.status_code;
            for (size_t i = 0U; i < tresp.header_count; ++i) {
                raw_hdrs.push_back(StoredHeader{
                    std::string(tresp.headers[i].name.data, tresp.headers[i].name.length),
                    std::string(tresp.headers[i].value.data, tresp.headers[i].value.length)});
            }
            if (tresp.body != nullptr && tresp.body_len > 0U) {
                raw_body.assign(tresp.body, tresp.body + tresp.body_len);
            }
            if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
        }

        /* 4. Handle Set-Cookie */
        if (req->cookies != nullptr && send_creds) {
            for (const StoredHeader& h : raw_hdrs) {
                if (ascii_lower(h.name) == "set-cookie") {
                    (void)gravity_net_cookie_jar_set_from_header(
                        req->cookies, cur_url, h.value.data(), h.value.size(), true);
                }
            }
        }

        /* 5. Handle 304 Not Modified revalidation */
        bool merged_from_304 = false;
        if (raw_status == GRAVITY_HTTP_STATUS_NOT_MODIFIED && req->cache != nullptr && needs_reval) {
            CachedHttpEntry merged{};
            if (cache_merge_not_modified(req->cache, cur_url, raw_hdrs, req->clock, &merged)) {
                raw_status = merged.status_code;
                raw_hdrs = std::move(merged.headers);
                raw_body = std::move(merged.body);
                merged_from_304 = true;
            }
        }

        /* 5b. RFC 9111 §4.4: Unsafe methods invalidate stored responses on non-error status. */
        if (req->cache != nullptr && is_unsafe_http_method(cur_method) &&
            raw_status >= GRAVITY_HTTP_STATUS_OK && raw_status < kHttpStatusClientErrorMin) {
            cache_store_response(req->cache, cur_url, kHttpCacheInvalidateSentinel, {}, {}, {},
                                 req->clock);
            auto invalidate_same_origin_hdr = [&](std::string_view hname) {
                std::string hdr_val;
                if (!find_header_ci(raw_hdrs, hname, &hdr_val) || hdr_val.empty()) return;
                GravityUrl* rel_u = nullptr;
                if (gravity_url_parse(hdr_val.data(), hdr_val.size(), cur_url, alloc, &rel_u) ==
                        GRAVITY_OK &&
                    rel_u != nullptr) {
                    const GravityOrigin rel_orig = gravity_url_origin(rel_u);
                    if (gravity_origin_same(&target_origin, &rel_orig)) {
                        cache_store_response(req->cache, rel_u, kHttpCacheInvalidateSentinel,
                                             {}, {}, {}, req->clock);
                    }
                    gravity_url_destroy(rel_u);
                }
            };
            invalidate_same_origin_hdr("location");
            invalidate_same_origin_hdr("content-location");
        }

        /* 6. Handle Redirects */
        std::string loc;
        if (is_redirect_status(raw_status) && find_header_ci(raw_hdrs, "location", &loc) && !loc.empty()) {
            if (req->redirect_mode == GRAVITY_REDIRECT_ERROR) {
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
            if (req->redirect_mode == GRAVITY_REDIRECT_MANUAL) {
                resp->response_type = GRAVITY_RESPONSE_OPAQUEREDIRECT;
                resp->url = cur_url;
                resp->redirected = false;
                resp->status_code = 0U;
                resp->headers.clear();
                resp->body.clear();
                resp->sniffed_mime.clear();
                *out_resp = resp;
                return GRAVITY_OK;
            }

            if (hop == max_redir) {
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }

            if (req->mode == GRAVITY_FETCH_MODE_CORS && is_cross_origin) {
                std::string acao, acac;
                (void)collect_combined_header_ci(raw_hdrs, "access-control-allow-origin", &acao);
                (void)collect_combined_header_ci(raw_hdrs, "access-control-allow-credentials", &acac);
                if (gravity_net_validate_cors(&effective_origin, cur_url, req->credentials,
                                              acao.data(), acao.size(), acac.data(),
                                              acac.size()) != GRAVITY_OK) {
                    gravity_net_response_destroy(resp);
                    gravity_url_destroy(cur_url);
                    return GRAVITY_ERR_SECURITY_BLOCKED;
                }
            }

            GravityUrl* next_url = nullptr;
            if (gravity_url_parse(loc.data(), loc.size(), cur_url, alloc, &next_url) != GRAVITY_OK ||
                next_url == nullptr) {
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SYNTAX;
            }
            const GravityStrSpan nsch = gravity_url_scheme(next_url);
            if (!gravity_str_eq_ascii_ci(nsch, {"http", 4U}) &&
                !gravity_str_eq_ascii_ci(nsch, {"https", 5U})) {
                gravity_url_destroy(next_url);
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }

            const GravityOrigin next_orig = gravity_url_origin(next_url);
            if (!gravity_origin_same(&target_origin, &next_orig)) {
                tainted_origin = true;
                std::erase_if(cur_headers, [](const StoredHeader& h) {
                    return ascii_lower(h.name) == "authorization";
                });
            }
            if ((raw_status == GRAVITY_HTTP_STATUS_SEE_OTHER &&
                 cur_method != GRAVITY_HTTP_GET && cur_method != GRAVITY_HTTP_HEAD) ||
                ((raw_status == GRAVITY_HTTP_STATUS_MOVED_PERMANENTLY ||
                  raw_status == GRAVITY_HTTP_STATUS_FOUND) &&
                 cur_method == GRAVITY_HTTP_POST)) {
                cur_method = GRAVITY_HTTP_GET;
                cur_body.clear();
                std::erase_if(cur_headers, [](const StoredHeader& h) {
                    const std::string lo = ascii_lower(h.name);
                    return lo == "content-encoding" || lo == "content-language" ||
                           lo == "content-location" || lo == "content-type";
                });
            }

            gravity_url_destroy(cur_url);
            cur_url = next_url;
            was_redirected = true;
            continue;
        }

        /* 7. CORS & Opaque Final Filtering */
        if (req->mode == GRAVITY_FETCH_MODE_CORS && is_cross_origin) {
            std::string acao, acac;
            (void)collect_combined_header_ci(raw_hdrs, "access-control-allow-origin", &acao);
            (void)collect_combined_header_ci(raw_hdrs, "access-control-allow-credentials", &acac);
            if (gravity_net_validate_cors(&effective_origin, cur_url, req->credentials,
                                          acao.data(), acao.size(), acac.data(),
                                          acac.size()) != GRAVITY_OK) {
                gravity_net_response_destroy(resp);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
        }

        if (req->cache != nullptr && !merged_from_304 && !req_no_store &&
            (cur_method == GRAVITY_HTTP_GET || cur_method == GRAVITY_HTTP_HEAD)) {
            cache_store_response(req->cache, cur_url, raw_status, cache_req_headers, raw_hdrs,
                                 raw_body, req->clock);
        }

        resp->url = cur_url;
        resp->redirected = was_redirected;

        if (req->mode == GRAVITY_FETCH_MODE_NO_CORS && is_cross_origin &&
            !req->internal_subresource) {
            resp->response_type = GRAVITY_RESPONSE_OPAQUE;
            resp->status_code = 0U;
            resp->headers.clear();
            resp->body.clear();
            resp->sniffed_mime.clear();
        } else {
            resp->response_type = (req->mode == GRAVITY_FETCH_MODE_CORS && is_cross_origin)
                                      ? GRAVITY_RESPONSE_CORS
                                      : GRAVITY_RESPONSE_BASIC;
            resp->status_code = raw_status;
            resp->body = std::move(raw_body);
            std::string ct, xcto;
            (void)find_header_ci(raw_hdrs, "content-type", &ct);
            const bool nosniff =
                find_header_ci(raw_hdrs, "x-content-type-options", &xcto) &&
                ascii_lower(trim_ws(xcto)) == "nosniff";
            const GravityStrSpan sniff = gravity_net_sniff_mime(
                ct.data(), ct.size(), nosniff, resp->body.data(), resp->body.size());
            resp->sniffed_mime.assign(sniff.data, sniff.length);
            resp->headers = (resp->response_type == GRAVITY_RESPONSE_CORS)
                                ? filter_cors_exposed_headers(raw_hdrs, req->credentials)
                                : std::move(raw_hdrs);
        }

        if (!req->integrity.empty()) {
            if (resp->response_type == GRAVITY_RESPONSE_OPAQUE ||
                !gravity_net_verify_integrity(req->integrity.data(), req->integrity.size(),
                                              resp->body.data(), resp->body.size())) {
                gravity_net_response_destroy(resp);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
        }

        if (stream_cbs != nullptr && !use_live_stream &&
            resp->response_type != GRAVITY_RESPONSE_OPAQUE) {
            if (stream_cbs->on_headers != nullptr) {
                std::vector<GravityHttpHeaderView> hvs;
                for (const auto& h : resp->headers) {
                    hvs.push_back({GravityStrSpan{h.name.data(), h.name.size()},
                                   GravityStrSpan{h.value.data(), h.value.size()}});
                }
                stream_cbs->on_headers(resp->status_code, hvs.data(), hvs.size(), stream_cbs->user_ctx);
            }
            if (stream_cbs->on_chunk != nullptr && !resp->body.empty()) {
                const GravityStatus cst =
                    stream_cbs->on_chunk(resp->body.data(), resp->body.size(), stream_cbs->user_ctx);
                if (cst != GRAVITY_OK) {
                    gravity_net_response_destroy(resp);
                    return cst;
                }
            }
        }

        *out_resp = resp;
        return GRAVITY_OK;
    }

    gravity_net_response_destroy(resp);
    gravity_url_destroy(cur_url);
    return GRAVITY_ERR_BUDGET_EXCEEDED;
}

void process_sse_line(GravitySseParser* p, std::string_view line) {
    if (line.empty()) {
        if (!p->has_data) {
            p->event_type = "message";
            return;
        }
        if (!p->data_buf.empty() && p->data_buf.back() == '\n') {
            p->data_buf.pop_back();
        }
        if (p->callback != nullptr) {
            GravitySseEvent ev{};
            ev.event_type = GravityStrSpan{p->event_type.data(), p->event_type.size()};
            ev.data = GravityStrSpan{p->data_buf.data(), p->data_buf.size()};
            ev.last_event_id = GravityStrSpan{p->last_event_id.data(), p->last_event_id.size()};
            ev.retry_ms = p->retry_ms;
            p->callback(&ev, p->user_ctx);
        }
        p->data_buf.clear();
        p->has_data = false;
        p->event_type = "message";
        p->retry_ms = -1;
        return;
    }
    if (line.front() == ':') return;

    std::string_view field = line;
    std::string_view val;
    const size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
        field = line.substr(0U, colon);
        val = line.substr(colon + 1U);
        if (!val.empty() && val.front() == ' ') val.remove_prefix(1U);
    }

    if (field == "event") {
        p->event_type.assign(val.data(), val.size());
    } else if (field == "data") {
        p->data_buf.append(val.data(), val.size());
        p->data_buf.push_back('\n');
        p->has_data = true;
    } else if (field == "id") {
        if (val.find('\0') == std::string_view::npos) {
            p->last_event_id.assign(val.data(), val.size());
        }
    } else if (field == "retry") {
        if (!val.empty()) {
            constexpr uint64_t kMaxSseRetryMs = static_cast<uint64_t>(INT32_MAX);
            uint64_t acc = 0ULL;
            bool all_dig = true;
            for (char c : val) {
                if (c < '0' || c > '9') { all_dig = false; break; }
                const uint64_t d = static_cast<uint64_t>(c - '0');
                if (acc < kMaxSseRetryMs) {
                    if (acc > (kMaxSseRetryMs - d) / static_cast<uint64_t>(GRAVITY_RADIX_DECIMAL)) {
                        acc = kMaxSseRetryMs;
                    } else {
                        acc = acc * static_cast<uint64_t>(GRAVITY_RADIX_DECIMAL) + d;
                    }
                }
            }
            if (all_dig) p->retry_ms = static_cast<int64_t>(acc);
        }
    }
}

} /* namespace */

extern "C" {

bool gravity_net_is_forbidden_header_name(const char* name, size_t len) {
    if (name == nullptr || len == 0U) return false;
    const std::string lo = ascii_lower(std::string_view(name, len));
    if (lo.starts_with("proxy-") || lo.starts_with("sec-")) return true;
    for (const std::string_view f : kForbiddenHeaders) {
        if (lo == f) return true;
    }
    return false;
}

bool gravity_net_is_forbidden_method(const char* method, size_t len) {
    if (method == nullptr || len == 0U) return true;
    const std::string lo = ascii_lower(std::string_view(method, len));
    return lo == "connect" || lo == "trace" || lo == "track";
}

GravityStatus gravity_net_request_create(GravityHttpMethod method,
                                         const char* url,
                                         size_t url_len,
                                         const GravityAllocator* allocator,
                                         GravityHttpRequest** out_req) {
    if (out_req == nullptr || url == nullptr || url_len == 0U) return GRAVITY_ERR_INVALID_ARG;
    *out_req = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    GravityUrl* parsed = nullptr;
    const GravityStatus ust = gravity_url_parse(url, url_len, nullptr, alloc, &parsed);
    if (ust != GRAVITY_OK) return ust;

    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHttpRequest), alignof(GravityHttpRequest));
    if (mem == nullptr) {
        gravity_url_destroy(parsed);
        return GRAVITY_ERR_OOM;
    }
    auto* req = new (mem) GravityHttpRequest();
    req->allocator = alloc;
    req->method = method;
    req->url = parsed;
    *out_req = req;
    return GRAVITY_OK;
}

void gravity_net_request_destroy(GravityHttpRequest* req) {
    if (req == nullptr) return;
    const GravityAllocator* alloc = req->allocator;
    gravity_url_destroy(req->url);
    gravity_url_destroy(req->referrer_url);
    req->~GravityHttpRequest();
    gravity_free_aligned(alloc, req, sizeof(GravityHttpRequest), alignof(GravityHttpRequest));
}

GravityStatus gravity_net_request_set_header(GravityHttpRequest* req,
                                             const char* name,
                                             size_t name_len,
                                             const char* value,
                                             size_t value_len) {
    if (req == nullptr || name == nullptr || name_len == 0U ||
        req->headers.size() >= GRAVITY_NET_MAX_HEADER_COUNT ||
        !is_valid_header_name(std::string_view(name, name_len)) ||
        !is_valid_header_value(std::string_view(value != nullptr ? value : "", value_len))) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (gravity_net_is_forbidden_header_name(name, name_len)) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    const std::string nm(name, name_len);
    const std::string val(value != nullptr ? value : "", value_len);
    for (StoredHeader& h : req->headers) {
        if (ascii_lower(h.name) == ascii_lower(nm)) {
            h.value = val;
            return GRAVITY_OK;
        }
    }
    req->headers.push_back(StoredHeader{nm, val});
    return GRAVITY_OK;
}

GravityStatus gravity_net_request_append_header(GravityHttpRequest* req,
                                                const char* name,
                                                size_t name_len,
                                                const char* value,
                                                size_t value_len) {
    if (req == nullptr || name == nullptr || name_len == 0U ||
        !is_valid_header_name(std::string_view(name, name_len)) ||
        !is_valid_header_value(std::string_view(value != nullptr ? value : "", value_len))) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (gravity_net_is_forbidden_header_name(name, name_len)) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    const std::string nm(name, name_len);
    const std::string val(value != nullptr ? value : "", value_len);
    for (StoredHeader& h : req->headers) {
        if (ascii_lower(h.name) == ascii_lower(nm)) {
            if (!val.empty()) {
                if (!h.value.empty()) h.value.append(", ");
                h.value.append(val);
            }
            return GRAVITY_OK;
        }
    }
    if (req->headers.size() >= GRAVITY_NET_MAX_HEADER_COUNT) return GRAVITY_ERR_BUDGET_EXCEEDED;
    req->headers.push_back(StoredHeader{nm, val});
    return GRAVITY_OK;
}

GravityStatus gravity_net_request_set_body(GravityHttpRequest* req,
                                           const uint8_t* data,
                                           size_t len) {
    if (req == nullptr || (data == nullptr && len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    if (len > 0U) req->body.assign(data, data + len);
    else req->body.clear();
    return GRAVITY_OK;
}

void gravity_net_request_set_mode(GravityHttpRequest* req,
                                  GravityFetchMode mode,
                                  GravityCredentialsMode credentials) {
    if (req == nullptr) return;
    req->mode = mode;
    req->credentials = credentials;
}

void gravity_net_request_set_internal_subresource(GravityHttpRequest* req,
                                                  bool internal_subresource) {
    if (req != nullptr) req->internal_subresource = internal_subresource;
}

void gravity_net_request_set_redirect_mode(GravityHttpRequest* req, GravityRedirectMode mode) {
    if (req != nullptr) req->redirect_mode = mode;
}

void gravity_net_request_set_referrer_url(GravityHttpRequest* req, const GravityUrl* referrer_url) {
    if (req == nullptr) return;
    gravity_url_destroy(req->referrer_url);
    req->referrer_url = clone_url(referrer_url, req->allocator);
}

void gravity_net_request_set_referrer_policy(GravityHttpRequest* req, GravityReferrerPolicy policy) {
    if (req != nullptr) req->referrer_policy = policy;
}

void gravity_net_request_set_clock(GravityHttpRequest* req, const GravityClockPort* clock) {
    if (req != nullptr) req->clock = clock;
}

void gravity_net_request_set_security_policies(GravityHttpRequest* req,
                                               const GravityHstsStore* hsts,
                                               bool block_mixed_content,
                                               const char* integrity_attr,
                                               size_t integrity_len) {
    if (req == nullptr) return;
    req->hsts = hsts;
    req->block_mixed_content = block_mixed_content;
    req->integrity.assign(integrity_attr != nullptr ? integrity_attr : "", integrity_len);
}

void gravity_net_request_set_preflight_cache(GravityHttpRequest* req,
                                             GravityPreflightCache* cache) {
    if (req != nullptr) req->preflight_cache = cache;
}

void gravity_net_request_set_origin(GravityHttpRequest* req, const GravityUrl* request_origin_url) {
    if (req == nullptr || request_origin_url == nullptr) return;
    const GravityOrigin o = gravity_url_origin(request_origin_url);
    req->has_request_origin = true;
    req->origin_scheme.assign(o.scheme.data != nullptr ? o.scheme.data : "", o.scheme.length);
    req->origin_host.assign(o.host.data != nullptr ? o.host.data : "", o.host.length);
    req->request_origin = GravityOrigin{
        GravityStrSpan{req->origin_scheme.data(), req->origin_scheme.size()},
        GravityStrSpan{req->origin_host.data(), req->origin_host.size()},
        o.port,
        o.is_opaque};
}

void gravity_net_request_set_session(GravityHttpRequest* req,
                                     GravityCookieJar* cookies,
                                     GravityHttpCache* cache,
                                     GravityReferrerPolicy referrer_policy,
                                     size_t max_redirects) {
    if (req == nullptr) return;
    req->cookies = cookies;
    req->cache = cache;
    req->referrer_policy = referrer_policy;
    req->max_redirects = max_redirects <= GRAVITY_NET_MAX_REDIRECTS
                             ? max_redirects
                             : static_cast<size_t>(GRAVITY_NET_MAX_REDIRECTS);
}

const GravityUrl* gravity_net_request_url(const GravityHttpRequest* req) {
    return req != nullptr ? req->url : nullptr;
}

bool gravity_net_request_requires_cors_preflight(const GravityHttpRequest* req) {
    if (req == nullptr) return false;
    if (req->method != GRAVITY_HTTP_GET && req->method != GRAVITY_HTTP_HEAD &&
        req->method != GRAVITY_HTTP_POST) {
        return true;
    }
    return !collect_cors_unsafe_headers(req->headers).empty();
}

GravityStrSpan gravity_net_sniff_mime(const char* content_type_header,
                                      size_t header_len,
                                      bool nosniff,
                                      const uint8_t* body,
                                      size_t body_len) {
    if (nosniff && content_type_header != nullptr && header_len > 0U) {
        return GravityStrSpan{content_type_header, header_len};
    }
    if (starts_with_ci(body, body_len, "<!DOCTYPE html") ||
        starts_with_ci(body, body_len, "<html") ||
        starts_with_ci(body, body_len, "<head") ||
        starts_with_ci(body, body_len, "<body")) {
        return GravityStrSpan{"text/html", 9U};
    }
    if (starts_with_ci(body, body_len, "<svg")) {
        return GravityStrSpan{"image/svg+xml", 13U};
    }
    if (starts_with_bytes(body, body_len, "\x89PNG\r\n\x1A\n")) {
        return GravityStrSpan{"image/png", 9U};
    }
    if (body != nullptr && body_len >= 3U && body[0] == 0xFFU && body[1] == 0xD8U && body[2] == 0xFFU) {
        return GravityStrSpan{"image/jpeg", 10U};
    }
    if (starts_with_bytes(body, body_len, "GIF87a") || starts_with_bytes(body, body_len, "GIF89a")) {
        return GravityStrSpan{"image/gif", 9U};
    }
    if (body != nullptr && body_len >= 12U &&
        std::memcmp(body, "RIFF", 4U) == 0 && std::memcmp(body + 8U, "WEBP", 4U) == 0) {
        return GravityStrSpan{"image/webp", 10U};
    }
    if (content_type_header != nullptr && header_len > 0U) {
        return GravityStrSpan{content_type_header, header_len};
    }
    return GravityStrSpan{"application/octet-stream", 24U};
}

GravityStatus gravity_net_fetch_stream(const GravityHttpRequest* req,
                                       const GravityTransportPort* transport,
                                       const GravityHttpStreamCallbacks* callbacks,
                                       const GravityAllocator* allocator,
                                       GravityHttpResponse** out_resp) {
    return fetch_execute_core(req, transport, callbacks, allocator, out_resp);
}

GravityStatus gravity_net_fetch(const GravityHttpRequest* req,
                                const GravityTransportPort* transport,
                                const GravityAllocator* allocator,
                                GravityHttpResponse** out_resp) {
    return fetch_execute_core(req, transport, nullptr, allocator, out_resp);
}

void gravity_net_response_destroy(GravityHttpResponse* resp) {
    if (resp == nullptr) return;
    const GravityAllocator* alloc = resp->allocator;
    gravity_url_destroy(resp->url);
    resp->~GravityHttpResponse();
    gravity_free_aligned(alloc, resp, sizeof(GravityHttpResponse), alignof(GravityHttpResponse));
}

GravityResponseType gravity_net_response_type(const GravityHttpResponse* resp) {
    return resp != nullptr ? resp->response_type : GRAVITY_RESPONSE_ERROR;
}

const GravityUrl* gravity_net_response_url(const GravityHttpResponse* resp) {
    if (resp == nullptr || resp->response_type == GRAVITY_RESPONSE_OPAQUE ||
        resp->response_type == GRAVITY_RESPONSE_OPAQUEREDIRECT) {
        return nullptr;
    }
    return resp->url;
}

bool gravity_net_response_redirected(const GravityHttpResponse* resp) {
    return resp != nullptr ? resp->redirected : false;
}

uint16_t gravity_net_response_status(const GravityHttpResponse* resp) {
    return resp != nullptr ? resp->status_code : 0U;
}

const char* gravity_net_response_status_text(const GravityHttpResponse* resp) {
    if (resp == nullptr || resp->response_type == GRAVITY_RESPONSE_OPAQUE ||
        resp->response_type == GRAVITY_RESPONSE_OPAQUEREDIRECT) {
        return "";
    }
    return status_text_for_code(resp->status_code);
}

size_t gravity_net_response_header_count(const GravityHttpResponse* resp) {
    return resp != nullptr ? resp->headers.size() : 0U;
}

bool gravity_net_response_header_at(const GravityHttpResponse* resp,
                                    size_t index,
                                    GravityHttpHeaderView* out_header) {
    if (resp == nullptr || out_header == nullptr || index >= resp->headers.size()) return false;
    out_header->name = GravityStrSpan{resp->headers[index].name.data(), resp->headers[index].name.size()};
    out_header->value = GravityStrSpan{resp->headers[index].value.data(), resp->headers[index].value.size()};
    return true;
}

bool gravity_net_response_get_header(const GravityHttpResponse* resp,
                                     const char* name,
                                     size_t name_len,
                                     GravityStrSpan* out_value) {
    if (resp == nullptr || name == nullptr || name_len == 0U || out_value == nullptr) return false;
    const std::string target = ascii_lower(std::string_view(name, name_len));
    for (const StoredHeader& h : resp->headers) {
        if (ascii_lower(h.name) == target) {
            *out_value = GravityStrSpan{h.value.data(), h.value.size()};
            return true;
        }
    }
    return false;
}

const uint8_t* gravity_net_response_body(const GravityHttpResponse* resp, size_t* out_len) {
    if (out_len != nullptr) *out_len = resp != nullptr ? resp->body.size() : 0U;
    return resp != nullptr ? resp->body.data() : nullptr;
}

GravityStrSpan gravity_net_response_sniffed_mime(const GravityHttpResponse* resp) {
    return resp != nullptr ? GravityStrSpan{resp->sniffed_mime.data(), resp->sniffed_mime.size()}
                           : GravityStrSpan{};
}

GravityStatus gravity_net_memory_transport_create(const GravityAllocator* allocator,
                                                  GravityMemoryTransport** out_mt) {
    if (out_mt == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_mt = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem =
        gravity_alloc_aligned(alloc, sizeof(GravityMemoryTransport), alignof(GravityMemoryTransport));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    auto* mt = new (mem) GravityMemoryTransport();
    mt->allocator = alloc;
    *out_mt = mt;
    return GRAVITY_OK;
}

void gravity_net_memory_transport_destroy(GravityMemoryTransport* mt) {
    if (mt == nullptr) return;
    const GravityAllocator* alloc = mt->allocator;
    mt->~GravityMemoryTransport();
    gravity_free_aligned(alloc, mt, sizeof(GravityMemoryTransport), alignof(GravityMemoryTransport));
}

GravityStatus gravity_net_memory_transport_register(GravityMemoryTransport* mt,
                                                    const char* url,
                                                    size_t url_len,
                                                    uint16_t status_code,
                                                    const GravityHttpHeaderView* headers,
                                                    size_t header_count,
                                                    const uint8_t* body,
                                                    size_t body_len) {
    if (mt == nullptr || url == nullptr || url_len == 0U) return GRAVITY_ERR_INVALID_ARG;
    GravityUrl* parsed = nullptr;
    if (gravity_url_parse(url, url_len, nullptr, mt->allocator, &parsed) != GRAVITY_OK) {
        return GRAVITY_ERR_SYNTAX;
    }
    const GravityStrSpan href = gravity_url_href(parsed);
    const std::string key(href.data, href.length);
    gravity_url_destroy(parsed);

    MemoryEntry e;
    e.status = status_code;
    for (size_t i = 0U; i < header_count; ++i) {
        e.headers.push_back(StoredHeader{
            std::string(headers[i].name.data, headers[i].name.length),
            std::string(headers[i].value.data, headers[i].value.length)});
    }
    if (body != nullptr && body_len > 0U) e.body.assign(body, body + body_len);
    mt->routes[key] = std::move(e);
    return GRAVITY_OK;
}

GravityTransportPort gravity_net_memory_transport_port(GravityMemoryTransport* mt) {
    return GravityTransportPort{&memory_execute, mt, nullptr};
}

GravitySseParser* gravity_sse_parser_create(GravitySseEventCallback callback,
                                            void* user_ctx,
                                            const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravitySseParser), alignof(GravitySseParser));
    if (mem == nullptr) return nullptr;
    auto* p = new (mem) GravitySseParser();
    p->allocator = alloc;
    p->callback = callback;
    p->user_ctx = user_ctx;
    return p;
}

void gravity_sse_parser_destroy(GravitySseParser* parser) {
    if (parser == nullptr) return;
    const GravityAllocator* alloc = parser->allocator;
    parser->~GravitySseParser();
    gravity_free_aligned(alloc, parser, sizeof(GravitySseParser), alignof(GravitySseParser));
}

GravityStatus gravity_sse_parser_feed(GravitySseParser* parser, const uint8_t* bytes, size_t len) {
    if (parser == nullptr || (bytes == nullptr && len > 0U)) return GRAVITY_ERR_INVALID_ARG;
    size_t i = 0U;
    if (!parser->stripped_bom) {
        parser->stripped_bom = true;
        if (len >= 3U && bytes[0] == 0xEFU && bytes[1] == 0xBBU && bytes[2] == 0xBFU) {
            i = 3U;
        }
    }
    for (; i < len; ++i) {
        const char c = static_cast<char>(bytes[i]);
        if (parser->pending_cr) {
            parser->pending_cr = false;
            if (c == '\n') continue;
        }
        if (c == '\r') {
            parser->pending_cr = true;
            process_sse_line(parser, parser->line_buf);
            parser->line_buf.clear();
        } else if (c == '\n') {
            process_sse_line(parser, parser->line_buf);
            parser->line_buf.clear();
        } else {
            parser->line_buf.push_back(c);
        }
    }
    return GRAVITY_OK;
}

GravityStatus gravity_sse_parser_finish(GravitySseParser* parser) {
    if (parser == nullptr) return GRAVITY_ERR_INVALID_ARG;
    parser->line_buf.clear();
    parser->data_buf.clear();
    parser->has_data = false;
    return GRAVITY_OK;
}

GravityStrSpan gravity_sse_parser_last_event_id(const GravitySseParser* parser) {
    return parser != nullptr
               ? GravityStrSpan{parser->last_event_id.data(), parser->last_event_id.size()}
               : GravityStrSpan{};
}

} /* extern "C" */
