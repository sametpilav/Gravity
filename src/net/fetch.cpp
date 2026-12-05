#include "net_internal.hpp"
#include "gravity/net/net.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

constexpr std::array<std::string_view, 18> kForbiddenHeaders = {{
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
    "te",
    "trailer",
    "upgrade"
}};

constexpr std::array<std::string_view, 3> kSafelistedHeaders = {{
    "accept",
    "accept-language",
    "content-language"
}};

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}

bool starts_with_bytes(const uint8_t* data, size_t len, std::string_view magic) noexcept {
    if (data == nullptr || len < magic.size()) return false;
    return std::memcmp(data, magic.data(), magic.size()) == 0;
}

bool starts_with_ci(const uint8_t* data, size_t len, std::string_view pat) noexcept {
    if (data == nullptr || len < pat.size()) return false;
    const GravityStrSpan a{reinterpret_cast<const char*>(data), pat.size()};
    const GravityStrSpan b{pat.data(), pat.size()};
    return gravity_str_eq_ascii_ci(a, b);
}

} /* namespace */

using gravity::net_internal::StoredHeader;

struct GravityHttpRequest {
    const GravityAllocator* allocator = nullptr;
    GravityHttpMethod method = GRAVITY_HTTP_GET;
    GravityUrl* url = nullptr;
    GravityFetchMode mode = GRAVITY_FETCH_MODE_SAME_ORIGIN;
    GravityCredentialsMode credentials = GRAVITY_CREDENTIALS_SAME_ORIGIN;
    GravityReferrerPolicy referrer_policy = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    size_t max_redirects = GRAVITY_NET_MAX_REDIRECTS;
    GravityCookieJar* cookies = nullptr;
    GravityHttpCache* cache = nullptr;
    bool has_request_origin = false;
    std::string origin_scheme;
    std::string origin_host;
    GravityOrigin request_origin{};
    std::vector<StoredHeader> headers;
    std::vector<uint8_t> body;
};

struct GravityHttpResponse {
    const GravityAllocator* allocator = nullptr;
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
    req->~GravityHttpRequest();
    gravity_free_aligned(alloc, req, sizeof(GravityHttpRequest), alignof(GravityHttpRequest));
}

GravityStatus gravity_net_request_set_header(GravityHttpRequest* req,
                                             const char* name,
                                             size_t name_len,
                                             const char* value,
                                             size_t value_len) {
    if (req == nullptr || name == nullptr || name_len == 0U ||
        req->headers.size() >= GRAVITY_NET_MAX_HEADER_COUNT) {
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

void gravity_net_request_set_mode(GravityHttpRequest* req,
                                  GravityFetchMode mode,
                                  GravityCredentialsMode credentials) {
    if (req == nullptr) return;
    req->mode = mode;
    req->credentials = credentials;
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
                                     GravityReferrerPolicy ref_policy,
                                     size_t max_redirects) {
    if (req == nullptr) return;
    req->cookies = cookies;
    req->cache = cache;
    req->referrer_policy = ref_policy;
    req->max_redirects = max_redirects <= GRAVITY_NET_MAX_REDIRECTS ? max_redirects : GRAVITY_NET_MAX_REDIRECTS;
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
    for (const StoredHeader& h : req->headers) {
        const std::string lo = ascii_lower(h.name);
        if (lo == "content-type") {
            const std::string ct = ascii_lower(h.value);
            if (!ct.starts_with("application/x-www-form-urlencoded") &&
                !ct.starts_with("multipart/form-data") && !ct.starts_with("text/plain")) {
                return true;
            }
            continue;
        }
        bool safelisted = false;
        for (const std::string_view s : kSafelistedHeaders) {
            if (lo == s) {
                safelisted = true;
                break;
            }
        }
        if (!safelisted) return true;
    }
    return false;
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
    if (content_type_header != nullptr && header_len > 0U) {
        return GravityStrSpan{content_type_header, header_len};
    }
    return GravityStrSpan{"application/octet-stream", 24U};
}

GravityStatus gravity_net_fetch(const GravityHttpRequest* req,
                                const GravityTransportPort* transport,
                                const GravityAllocator* allocator,
                                GravityHttpResponse** out_resp) {
    if (req == nullptr || transport == nullptr || transport->execute == nullptr ||
        out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_resp = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    GravityUrl* cur_url = nullptr;
    const GravityStrSpan init_href = gravity_url_href(req->url);
    if (gravity_url_parse(init_href.data, init_href.length, nullptr, alloc, &cur_url) != GRAVITY_OK) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    GravityHttpMethod cur_method = req->method;
    std::vector<uint8_t> cur_body = req->body;
    size_t redirects = 0U;
    bool tainted_origin = false;

    while (true) {
        const GravityOrigin target_origin = gravity_url_origin(cur_url);
        const bool cross_origin =
            req->has_request_origin && !gravity_origin_same(&req->request_origin, &target_origin);
        if (req->mode == GRAVITY_FETCH_MODE_SAME_ORIGIN && cross_origin) {
            gravity_url_destroy(cur_url);
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }

        /* Cache lookup for GET requests */
        const gravity::net_internal::CachedHttpEntry* cached = nullptr;
        if (cur_method == GRAVITY_HTTP_GET && req->cache != nullptr &&
            gravity::net_internal::cache_lookup(req->cache, cur_url, &cached)) {
            if (!cached->requires_revalidation) {
                void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHttpResponse),
                                                  alignof(GravityHttpResponse));
                if (mem == nullptr) {
                    gravity_url_destroy(cur_url);
                    return GRAVITY_ERR_OOM;
                }
                auto* resp = new (mem) GravityHttpResponse();
                resp->allocator = alloc;
                resp->status_code = cached->status_code;
                resp->headers = cached->headers;
                resp->body = cached->body;
                GravityStrSpan ct{};
                for (const auto& h : resp->headers) {
                    if (ascii_lower(h.name) == "content-type") {
                        ct = GravityStrSpan{h.value.data(), h.value.size()};
                        break;
                    }
                }
                const GravityStrSpan sniff = gravity_net_sniff_mime(
                    ct.data, ct.length, false, resp->body.data(), resp->body.size());
                resp->sniffed_mime.assign(sniff.data, sniff.length);
                gravity_url_destroy(cur_url);
                *out_resp = resp;
                return GRAVITY_OK;
            }
        }

        if (cross_origin && req->mode == GRAVITY_FETCH_MODE_CORS &&
            gravity_net_request_requires_cors_preflight(req)) {
            GravityTransportRequest preflight{};
            preflight.method = GRAVITY_HTTP_OPTIONS;
            preflight.url = cur_url;
            GravityTransportResponse pre_resp{};
            const GravityStatus pst = transport->execute(&preflight, &pre_resp, transport->user_ctx);
            if (pst != GRAVITY_OK) {
                if (pre_resp.release != nullptr) pre_resp.release(&pre_resp, pre_resp.release_ctx);
                gravity_url_destroy(cur_url);
                return pst;
            }
            const bool pre_ok = pre_resp.status_code >= GRAVITY_HTTP_STATUS_OK &&
                                pre_resp.status_code < 300U;
            GravityStrSpan acao{};
            GravityStrSpan acac{};
            for (size_t i = 0U; i < pre_resp.header_count; ++i) {
                if (gravity_str_eq_ascii_ci(pre_resp.headers[i].name,
                                            {"access-control-allow-origin", 27U})) {
                    acao = pre_resp.headers[i].value;
                } else if (gravity_str_eq_ascii_ci(pre_resp.headers[i].name,
                                                   {"access-control-allow-credentials", 32U})) {
                    acac = pre_resp.headers[i].value;
                }
            }
            const GravityOrigin eff_orig = tainted_origin ? GravityOrigin{{}, {}, 0, true} : req->request_origin;
            const GravityStatus cors_pre = gravity_net_validate_cors(
                &eff_orig, cur_url, req->credentials, acao.data, acao.length, acac.data, acac.length);
            if (pre_resp.release != nullptr) pre_resp.release(&pre_resp, pre_resp.release_ctx);
            if (!pre_ok || cors_pre != GRAVITY_OK) {
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
        }

        std::vector<StoredHeader> dynamic_hdrs;
        if (req->cookies != nullptr && req->credentials != GRAVITY_CREDENTIALS_OMIT) {
            GravityOwnedBuffer cookie_hdr{};
            if (gravity_net_cookie_jar_format_header(req->cookies, cur_url, alloc, &cookie_hdr) ==
                    GRAVITY_OK &&
                cookie_hdr.length > 0U) {
                dynamic_hdrs.push_back(StoredHeader{
                    "Cookie", std::string(reinterpret_cast<const char*>(cookie_hdr.data), cookie_hdr.length)});
            }
            gravity_owned_buffer_free(&cookie_hdr);
        }
        if (cached != nullptr && !cached->etag.empty()) {
            dynamic_hdrs.push_back(StoredHeader{"If-None-Match", cached->etag});
        }
        if (req->has_request_origin && !req->request_origin.is_opaque &&
            req->referrer_policy != GRAVITY_REFERRER_NO_REFERRER) {
            const GravityStrSpan tsch = gravity_url_scheme(cur_url);
            const bool downgrade =
                (req->origin_scheme == "https" && !gravity_str_eq_ascii_ci(tsch, {"https", 5U}));
            if (!(req->referrer_policy == GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN &&
                  downgrade)) {
                std::string ref = req->origin_scheme + "://" + req->origin_host + "/";
                dynamic_hdrs.push_back(StoredHeader{"Referer", std::move(ref)});
            }
        }

        std::vector<GravityHttpHeaderView> hdr_views;
        hdr_views.reserve(req->headers.size() + dynamic_hdrs.size());
        for (const StoredHeader& h : req->headers) {
            hdr_views.push_back(GravityHttpHeaderView{
                GravityStrSpan{h.name.data(), h.name.size()},
                GravityStrSpan{h.value.data(), h.value.size()},
            });
        }
        for (const StoredHeader& h : dynamic_hdrs) {
            hdr_views.push_back(GravityHttpHeaderView{
                GravityStrSpan{h.name.data(), h.name.size()},
                GravityStrSpan{h.value.data(), h.value.size()},
            });
        }

        GravityTransportRequest treq{};
        treq.method = cur_method;
        treq.url = cur_url;
        treq.headers = hdr_views.data();
        treq.header_count = hdr_views.size();
        treq.body = cur_body.empty() ? nullptr : cur_body.data();
        treq.body_len = cur_body.size();

        GravityTransportResponse tresp{};
        const GravityStatus ex = transport->execute(&treq, &tresp, transport->user_ctx);
        if (ex != GRAVITY_OK) {
            if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
            gravity_url_destroy(cur_url);
            return ex;
        }

        GravityStrSpan acao{};
        GravityStrSpan acac{};
        GravityStrSpan ct{};
        GravityStrSpan loc{};
        bool nosniff = false;
        for (size_t i = 0U; i < tresp.header_count; ++i) {
            const GravityHttpHeaderView& hv = tresp.headers[i];
            if (gravity_str_eq_ascii_ci(hv.name, {"access-control-allow-origin", 27U})) {
                acao = hv.value;
            } else if (gravity_str_eq_ascii_ci(hv.name, {"access-control-allow-credentials", 32U})) {
                acac = hv.value;
            } else if (gravity_str_eq_ascii_ci(hv.name, {"content-type", 12U})) {
                ct = hv.value;
            } else if (gravity_str_eq_ascii_ci(hv.name, {"location", 8U})) {
                loc = hv.value;
            } else if (gravity_str_eq_ascii_ci(hv.name, {"x-content-type-options", 22U}) &&
                       gravity_str_eq_ascii_ci(hv.value, {"nosniff", 7U})) {
                nosniff = true;
            } else if (gravity_str_eq_ascii_ci(hv.name, {"set-cookie", 10U}) &&
                       req->cookies != nullptr && req->credentials != GRAVITY_CREDENTIALS_OMIT) {
                gravity_net_cookie_jar_set_from_header(
                    req->cookies, cur_url, hv.value.data, hv.value.length, true);
            }
        }

        if (cross_origin && req->mode == GRAVITY_FETCH_MODE_CORS) {
            const GravityOrigin eff_orig = tainted_origin ? GravityOrigin{{}, {}, 0, true} : req->request_origin;
            if (gravity_net_validate_cors(&eff_orig, cur_url, req->credentials,
                                          acao.data, acao.length, acac.data, acac.length) !=
                GRAVITY_OK) {
                if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_SECURITY_BLOCKED;
            }
        }

        const bool is_redirect =
            (tresp.status_code == GRAVITY_HTTP_STATUS_MOVED_PERMANENTLY ||
             tresp.status_code == GRAVITY_HTTP_STATUS_FOUND || tresp.status_code == 303U ||
             tresp.status_code == GRAVITY_HTTP_STATUS_TEMPORARY_REDIRECT ||
             tresp.status_code == GRAVITY_HTTP_STATUS_PERMANENT_REDIRECT) &&
            loc.data != nullptr && loc.length > 0U;
        if (is_redirect) {
            if (redirects >= req->max_redirects) {
                if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
                gravity_url_destroy(cur_url);
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            GravityUrl* next_url = nullptr;
            const GravityStatus lst =
                gravity_url_parse(loc.data, loc.length, cur_url, alloc, &next_url);
            const uint16_t code = tresp.status_code;
            if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
            if (lst != GRAVITY_OK) {
                gravity_url_destroy(cur_url);
                return lst;
            }
            const GravityOrigin next_orig = gravity_url_origin(next_url);
            if (!gravity_origin_same(&target_origin, &next_orig) &&
                req->has_request_origin && !gravity_origin_same(&req->request_origin, &target_origin)) {
                tainted_origin = true;
            }
            if ((code == GRAVITY_HTTP_STATUS_MOVED_PERMANENTLY ||
                 code == GRAVITY_HTTP_STATUS_FOUND || code == 303U) &&
                cur_method == GRAVITY_HTTP_POST) {
                cur_method = GRAVITY_HTTP_GET;
                cur_body.clear();
            }
            gravity_url_destroy(cur_url);
            cur_url = next_url;
            ++redirects;
            continue;
        }

        /* 304 Not Modified hits cache cleanly */
        void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHttpResponse), alignof(GravityHttpResponse));
        if (mem == nullptr) {
            if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
            gravity_url_destroy(cur_url);
            return GRAVITY_ERR_OOM;
        }
        auto* resp = new (mem) GravityHttpResponse();
        resp->allocator = alloc;
        if (tresp.status_code == GRAVITY_HTTP_STATUS_NOT_MODIFIED && cached != nullptr) {
            resp->status_code = cached->status_code;
            resp->headers = cached->headers;
            resp->body = cached->body;
        } else {
            resp->status_code = tresp.status_code;
            for (size_t i = 0U; i < tresp.header_count; ++i) {
                resp->headers.push_back(StoredHeader{
                    std::string(tresp.headers[i].name.data, tresp.headers[i].name.length),
                    std::string(tresp.headers[i].value.data, tresp.headers[i].value.length)});
            }
            if (tresp.body != nullptr && tresp.body_len > 0U) {
                resp->body.assign(tresp.body, tresp.body + tresp.body_len);
            }
            if (cur_method == GRAVITY_HTTP_GET && req->cache != nullptr) {
                gravity::net_internal::cache_store_response(
                    req->cache, cur_url, resp->status_code, resp->headers, resp->body);
            }
        }
        const GravityStrSpan sniff = gravity_net_sniff_mime(
            ct.data, ct.length, nosniff, resp->body.data(), resp->body.size());
        resp->sniffed_mime.assign(sniff.data, sniff.length);

        if (tresp.release != nullptr) tresp.release(&tresp, tresp.release_ctx);
        gravity_url_destroy(cur_url);
        *out_resp = resp;
        return GRAVITY_OK;
    }
}

void gravity_net_response_destroy(GravityHttpResponse* resp) {
    if (resp == nullptr) return;
    const GravityAllocator* alloc = resp->allocator;
    resp->~GravityHttpResponse();
    gravity_free_aligned(alloc, resp, sizeof(GravityHttpResponse), alignof(GravityHttpResponse));
}

uint16_t gravity_net_response_status(const GravityHttpResponse* resp) {
    return resp != nullptr ? resp->status_code : 0U;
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
    return GravityTransportPort{&memory_execute, mt};
}

} /* extern "C" */
