#include "gravity/adapters/net_curl.h"
#include "gravity/url/url.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
#include <curl/curl.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace {

constexpr char kDefaultUserAgent[] = "GravityEngine/0.1";
#if !defined(GRAVITY_NET_CURL_USE_LIBCURL) && defined(_WIN32)
constexpr size_t kMaxCachedConnections = 8U;
constexpr size_t kReadChunkBytes = 16384U;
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

} /* namespace */

#if !defined(GRAVITY_NET_CURL_USE_LIBCURL) && defined(_WIN32)
struct CachedWinHttpConn {
    bool is_https = false;
    uint16_t port = 0U;
    std::wstring host;
    HINTERNET h_connect = nullptr;
};
#endif

struct GravityNetCurlTransport {
    const GravityAllocator* allocator = nullptr;
    GravityNetCurlConfig config{};
    mutable std::mutex pool_mutex;
#if defined(GRAVITY_NET_CURL_USE_LIBCURL)
    mutable CURL* pooled_curl = nullptr;
#elif defined(_WIN32)
    mutable HINTERNET pooled_session = nullptr;
    mutable std::vector<CachedWinHttpConn> pooled_conns;
#endif
};

namespace {

#if defined(GRAVITY_NET_CURL_USE_LIBCURL)

std::once_flag g_curl_init_once;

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
        if (hb->stream_cbs != nullptr && !hb->headers_sent && hb->status_code >= 200U &&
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

GravityStatus execute_backend_ex(const GravityNetCurlTransport* tr,
                                 const GravityTransportRequest* req,
                                 GravityTransportResponse* out_resp,
                                 const GravityHttpStreamCallbacks* stream_cbs) {
    std::call_once(g_curl_init_once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });

    const GravityStrSpan scheme_sp = gravity_url_scheme(req->url);
    const std::string_view scheme(scheme_sp.data != nullptr ? scheme_sp.data : "", scheme_sp.length);
    if (scheme != "http" && scheme != "https") {
        return GRAVITY_ERR_INVALID_ARG;
    }

    const GravityStrSpan href_sp = gravity_url_href(req->url);
    const std::string href(href_sp.data != nullptr ? href_sp.data : "", href_sp.length);

    CURL* curl = nullptr;
    {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        if (tr->pooled_curl != nullptr) {
            curl = tr->pooled_curl;
            tr->pooled_curl = nullptr;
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
        if (next != nullptr) {
            slist = next;
        }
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
    {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        if (tr->pooled_curl == nullptr) {
            tr->pooled_curl = curl;
            curl = nullptr;
        }
    }
    if (curl != nullptr) {
        curl_easy_cleanup(curl);
    }

    if (wb.stream_err != GRAVITY_OK) {
        return wb.stream_err;
    }
    if (wb.overflow) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    if (rc != CURLE_OK) {
        return GRAVITY_ERR_IO;
    }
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

    return finalize_response(tr->allocator, static_cast<uint16_t>(status_code),
                             std::move(hb.headers), wb.body, out_resp);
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

GravityStatus execute_backend_ex(const GravityNetCurlTransport* tr,
                                 const GravityTransportRequest* req,
                                 GravityTransportResponse* out_resp,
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
    if (target.front() == '/' && target.size() > 1U && query_sp.length == 0U) {
        /* Target already contains leading slash */
    }
    const std::wstring w_target = utf8_to_wide(target);
    const std::wstring w_ua = utf8_to_wide(
        tr->config.user_agent != nullptr ? tr->config.user_agent : kDefaultUserAgent);

    auto acquire_session = [&]() -> HINTERNET {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        if (tr->pooled_session == nullptr) {
            tr->pooled_session = WinHttpOpen(
                w_ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS, 0);
            if (tr->pooled_session != nullptr) {
                const int conn_ms = static_cast<int>(tr->config.connect_timeout_ms);
                const int xfer_ms = static_cast<int>(tr->config.transfer_timeout_ms);
                WinHttpSetTimeouts(tr->pooled_session, conn_ms, conn_ms, xfer_ms, xfer_ms);
            }
        }
        return tr->pooled_session;
    };

    HINTERNET h_session = acquire_session();
    if (h_session == nullptr) {
        return GRAVITY_ERR_IO;
    }

    auto acquire_conn = [&]() -> HINTERNET {
        std::lock_guard<std::mutex> lock(tr->pool_mutex);
        for (size_t i = 0U; i < tr->pooled_conns.size(); ++i) {
            CachedWinHttpConn& c = tr->pooled_conns[i];
            if (c.is_https == is_https && c.port == port && c.host == w_host &&
                c.h_connect != nullptr) {
                HINTERNET hc = c.h_connect;
                tr->pooled_conns.erase(tr->pooled_conns.begin() + static_cast<ptrdiff_t>(i));
                return hc;
            }
        }
        return WinHttpConnect(h_session, w_host.c_str(), static_cast<INTERNET_PORT>(port), 0);
    };
    auto release_conn = [&](HINTERNET hc, bool reusable) {
        if (hc == nullptr) return;
        if (reusable) {
            std::lock_guard<std::mutex> lock(tr->pool_mutex);
            if (tr->pooled_conns.size() >= kMaxCachedConnections) {
                WinHttpCloseHandle(tr->pooled_conns.front().h_connect);
                tr->pooled_conns.erase(tr->pooled_conns.begin());
            }
            tr->pooled_conns.push_back(CachedWinHttpConn{is_https, port, w_host, hc});
            return;
        }
        WinHttpCloseHandle(hc);
    };

    HINTERNET h_connect = acquire_conn();
    if (h_connect == nullptr) {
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

    HINTERNET h_request = nullptr;
    BOOL req_ok = FALSE;
    const bool allow_retry =
        (req->method == GRAVITY_HTTP_GET || req->method == GRAVITY_HTTP_HEAD);
    for (int attempt = 0; attempt < (allow_retry ? 2 : 1); ++attempt) {
        h_request = WinHttpOpenRequest(
            h_connect, w_method.c_str(), w_target.c_str(), nullptr, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (h_request == nullptr) {
            release_conn(h_connect, false);
            if (attempt == 0 && allow_retry) {
                h_connect = WinHttpConnect(h_session, w_host.c_str(), static_cast<INTERNET_PORT>(port), 0);
                if (h_connect != nullptr) continue;
            }
            return GRAVITY_ERR_IO;
        }

        DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(h_request, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy));
#ifdef WINHTTP_OPTION_DECOMPRESSION
        DWORD decomp_flags = WINHTTP_DECOMPRESSION_FLAG_ALL;
        (void)WinHttpSetOption(h_request, WINHTTP_OPTION_DECOMPRESSION, &decomp_flags, sizeof(decomp_flags));
#endif
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
        if (tr->config.enable_http2 && attempt == 0) {
            DWORD h2_flag = WINHTTP_PROTOCOL_FLAG_HTTP2;
            (void)WinHttpSetOption(h_request, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &h2_flag, sizeof(h2_flag));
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
        if (sent && WinHttpReceiveResponse(h_request, nullptr)) {
            req_ok = TRUE;
            break;
        }
        WinHttpCloseHandle(h_request);
        h_request = nullptr;
        release_conn(h_connect, false);
        h_connect = nullptr;
        if (attempt == 0 && allow_retry) {
            h_connect = WinHttpConnect(h_session, w_host.c_str(), static_cast<INTERNET_PORT>(port), 0);
            if (h_connect != nullptr) continue;
        }
    }
    if (!req_ok || h_request == nullptr) {
        release_conn(h_connect, false);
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

    if (stream_err != GRAVITY_OK) {
        return stream_err;
    }
    if (overflow) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    if (io_err) {
        return GRAVITY_ERR_IO;
    }
    if (stream_cbs != nullptr) {
        return GRAVITY_OK;
    }
    return finalize_response(tr->allocator, static_cast<uint16_t>(status_code),
                             std::move(parsed_hdrs), body, out_resp);
}

#else

GravityStatus execute_backend_ex(const GravityNetCurlTransport*,
                                 const GravityTransportRequest*,
                                 GravityTransportResponse*,
                                 const GravityHttpStreamCallbacks*) {
    return GRAVITY_ERR_INVALID_ARG;
}

#endif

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
        if (transport->pooled_curl != nullptr) {
            curl_easy_cleanup(transport->pooled_curl);
            transport->pooled_curl = nullptr;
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
