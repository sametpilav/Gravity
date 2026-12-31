#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int test_forbidden_headers_and_methods() {
    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_header_name("Cookie", 6U));
    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_header_name("Host", 4U));
    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_header_name("Origin", 6U));
    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_header_name("Sec-Fetch-Site", 14U));
    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_header_name("Proxy-Authorization", 19U));
    GRAVITY_TEST_CHECK(!gravity_net_is_forbidden_header_name("Accept", 6U));

    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_method("CONNECT", 7U));
    GRAVITY_TEST_CHECK(gravity_net_is_forbidden_method("track", 5U));
    GRAVITY_TEST_CHECK(!gravity_net_is_forbidden_method("GET", 3U));

    GravityHttpRequest* req = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_request_create(GRAVITY_HTTP_GET, "https://app.test/api", 20U,
                                                  nullptr, &req) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_request_set_header(req, "Cookie", 6U, "a=b", 3U) ==
                       GRAVITY_ERR_SECURITY_BLOCKED);
    GRAVITY_TEST_CHECK(gravity_net_request_set_header(req, "Accept", 6U, "application/json", 16U) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(!gravity_net_request_requires_cors_preflight(req));

    GRAVITY_TEST_CHECK(gravity_net_request_set_header(req, "X-Gravity-Token", 15U, "123", 3U) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_request_requires_cors_preflight(req));
    gravity_net_request_destroy(req);
    return 0;
}

int test_mime_sniffing_and_cors() {
    const uint8_t png_magic[] = {0x89U, 'P', 'N', 'G', '\r', '\n', 0x1AU, '\n', 0U};
    const GravityStrSpan m1 = gravity_net_sniff_mime("text/plain", 10U, false, png_magic, sizeof(png_magic));
    GRAVITY_TEST_CHECK(std::string_view(m1.data, m1.length) == "image/png");

    const GravityStrSpan m2 = gravity_net_sniff_mime("text/plain", 10U, true, png_magic, sizeof(png_magic));
    GRAVITY_TEST_CHECK(std::string_view(m2.data, m2.length) == "text/plain");

    GravityUrl* orig_u = nullptr;
    GravityUrl* target_u = nullptr;
    GRAVITY_TEST_CHECK(gravity_url_parse("https://app.example/", 20U, nullptr, nullptr, &orig_u) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_url_parse("https://api.example/data", 24U, nullptr, nullptr, &target_u) ==
                       GRAVITY_OK);
    const GravityOrigin orig = gravity_url_origin(orig_u);

    /* Wildcard '*' allowed without credentials, FORBIDDEN with credentials=include */
    GRAVITY_TEST_CHECK(gravity_net_validate_cors(&orig, target_u, GRAVITY_CREDENTIALS_SAME_ORIGIN,
                                                 "*", 1U, nullptr, 0U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_validate_cors(&orig, target_u, GRAVITY_CREDENTIALS_INCLUDE,
                                                 "*", 1U, "true", 4U) == GRAVITY_ERR_SECURITY_BLOCKED);
    GRAVITY_TEST_CHECK(gravity_net_validate_cors(&orig, target_u, GRAVITY_CREDENTIALS_INCLUDE,
                                                 "https://app.example", 19U, "true", 4U) == GRAVITY_OK);

    gravity_url_destroy(orig_u);
    gravity_url_destroy(target_u);
    return 0;
}

int test_csp_and_memory_fetch() {
    auto self_u = gravity::Url::parse("https://app.example/index.html");
    const std::string hdr =
        "default-src 'self'; script-src 'nonce-secret123' https://cdn.example; img-src *.media.example";
    GravityCspPolicy* csp = nullptr;
    GRAVITY_TEST_CHECK(gravity_csp_parse(hdr.data(), hdr.size(), self_u.handle(), nullptr, &csp) ==
                       GRAVITY_OK);

    auto same_style = gravity::Url::parse("https://app.example/main.css");
    auto bad_style = gravity::Url::parse("https://evil.example/main.css");
    auto good_img = gravity::Url::parse("https://a.media.example/pic.png");
    GRAVITY_TEST_CHECK(gravity_csp_allows_url(csp, GRAVITY_CSP_STYLE_SRC, same_style.handle()));
    GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_STYLE_SRC, bad_style.handle()));
    GRAVITY_TEST_CHECK(gravity_csp_allows_url(csp, GRAVITY_CSP_IMG_SRC, good_img.handle()));
    GRAVITY_TEST_CHECK(gravity_csp_allows_inline(csp, GRAVITY_CSP_SCRIPT_SRC, "secret123", 9U));
    GRAVITY_TEST_CHECK(!gravity_csp_allows_inline(csp, GRAVITY_CSP_SCRIPT_SRC, "wrong", 5U));
    gravity_csp_destroy(csp);

    auto mt = gravity::MemoryTransport::create();
    const std::array<GravityHttpHeaderView, 1> hdrs = {{
        {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"text/html", 9U}},
    }};
    const std::string html = "<!DOCTYPE html><p>Ok</p>";
    GRAVITY_TEST_CHECK(mt.add_route("https://app.example/ok", GRAVITY_HTTP_STATUS_OK, hdrs,
                                    {reinterpret_cast<const uint8_t*>(html.data()), html.size()}) ==
                       GRAVITY_OK);

    GravityHttpRequest* req = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_request_create(GRAVITY_HTTP_GET, "https://app.example/ok", 22U,
                                                  nullptr, &req) == GRAVITY_OK);
    const GravityTransportPort port = mt.port();
    GravityHttpResponse* resp = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_response_status(resp) == GRAVITY_HTTP_STATUS_OK);
    GRAVITY_TEST_CHECK(
        std::string_view(gravity_net_response_sniffed_mime(resp).data,
                         gravity_net_response_sniffed_mime(resp).length) == "text/html");

    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);
    return 0;
}

int test_redirects_cookies_cache_and_storage() {
    /* 1. CookieJar domain, path, Secure & HttpOnly */
    GravityCookieJar* jar = gravity_net_cookie_jar_create(nullptr);
    auto https_u = gravity::Url::parse("https://sub.example.com/app/home");
    auto http_u = gravity::Url::parse("http://sub.example.com/app/home");
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, https_u.handle(), "sid=abc; Path=/app; Secure; HttpOnly", 36U, true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, https_u.handle(), "js=nope; HttpOnly", 17U, false) == GRAVITY_ERR_SECURITY_BLOCKED);

    GravityOwnedBuffer c_https{};
    GravityOwnedBuffer c_http{};
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_format_header(jar, https_u.handle(), nullptr, &c_https) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(c_https.data), c_https.length) ==
                       "sid=abc");
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_format_header(jar, http_u.handle(), nullptr, &c_http) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(c_http.length == 0U); /* Secure cookie omitted on plain HTTP */
    gravity_owned_buffer_free(&c_https);
    gravity_owned_buffer_free(&c_http);

    /* 2. Redirect + Cache + Cookie integration via MemoryTransport */
    auto mt = gravity::MemoryTransport::create();
    const std::array<GravityHttpHeaderView, 2> redir_hdrs = {{
        {GravityStrSpan{"Location", 8U}, GravityStrSpan{"/final", 6U}},
        {GravityStrSpan{"Set-Cookie", 10U}, GravityStrSpan{"step=1; Path=/", 14U}},
    }};
    GRAVITY_TEST_CHECK(mt.add_route("https://app.test/start", GRAVITY_HTTP_STATUS_MOVED_PERMANENTLY,
                                    redir_hdrs, {}) == GRAVITY_OK);

    const std::array<GravityHttpHeaderView, 2> final_hdrs = {{
        {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"text/plain", 10U}},
        {GravityStrSpan{"Cache-Control", 13U}, GravityStrSpan{"max-age=60", 10U}},
    }};
    const std::string body = "cached-ok";
    GRAVITY_TEST_CHECK(mt.add_route("https://app.test/final", GRAVITY_HTTP_STATUS_OK, final_hdrs,
                                    {reinterpret_cast<const uint8_t*>(body.data()), body.size()}) ==
                       GRAVITY_OK);

    GravityHttpCache* cache = gravity_net_http_cache_create(nullptr);
    GravityHttpRequest* req = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_request_create(GRAVITY_HTTP_GET, "https://app.test/start", 22U,
                                                  nullptr, &req) == GRAVITY_OK);
    gravity_net_request_set_session(req, jar, cache, GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN, 5U);
    const GravityTransportPort port = mt.port();
    GravityHttpResponse* resp = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_response_status(resp) == GRAVITY_HTTP_STATUS_OK);
    size_t rlen = 0U;
    const uint8_t* rb = gravity_net_response_body(resp, &rlen);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(rb), rlen) == "cached-ok");
    GRAVITY_TEST_CHECK(gravity_net_http_cache_count(cache) == 1U);

    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);
    gravity_net_http_cache_destroy(cache);
    gravity_net_cookie_jar_destroy(jar);

    /* 3. Origin-scoped Storage */
    GravityStorage* store = gravity_storage_create_memory(nullptr);
    GravityStoragePort sport = gravity_storage_port(store);
    const GravityOrigin orig = https_u.origin();
    GRAVITY_TEST_CHECK(sport.set_item(&orig, "theme", 5U, "dark", 4U, sport.user_ctx) == GRAVITY_OK);
    GravityOwnedBuffer sval{};
    bool found = false;
    GRAVITY_TEST_CHECK(sport.get_item(&orig, "theme", 5U, nullptr, &sval, &found, sport.user_ctx) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(found && std::string(reinterpret_cast<const char*>(sval.data), sval.length) == "dark");
    gravity_owned_buffer_free(&sval);
    gravity_storage_destroy(store);
    return 0;
}

int test_phase15_redirects_body_cors_preflight_cache() {
    struct MockState {
        std::vector<std::string> log;
        std::string last_body;
        std::string last_auth;
        bool redirect_mode = false;
        int put_calls = 0;
        int opt_calls = 0;
    } state;

    GravityTransportPort port{};
    port.user_ctx = &state;
    port.execute = [](const GravityTransportRequest* req, GravityTransportResponse* out, void* ctx) -> GravityStatus {
        auto* st = static_cast<MockState*>(ctx);
        const GravityStrSpan href_sp = gravity_url_href(req->url);
        const std::string href(href_sp.data, href_sp.length);
        st->log.push_back(href);
        if (req->body != nullptr && req->body_len > 0U) {
            st->last_body.assign(reinterpret_cast<const char*>(req->body), req->body_len);
        } else {
            st->last_body.clear();
        }
        st->last_auth.clear();
        for (size_t i = 0U; i < req->header_count; ++i) {
            const std::string_view n(req->headers[i].name.data, req->headers[i].name.length);
            const std::string_view v(req->headers[i].value.data, req->headers[i].value.length);
            if (n == "Authorization") st->last_auth = std::string(v);
        }

        struct Owned {
            std::vector<std::pair<std::string, std::string>> h;
            std::vector<GravityHttpHeaderView> views;
            std::string body;
        };
        auto* ow = new Owned();

        if (req->method == GRAVITY_HTTP_OPTIONS) {
            ++st->opt_calls;
            ow->h.emplace_back("Access-Control-Allow-Origin", "https://app.example");
            ow->h.emplace_back("Access-Control-Allow-Methods", "PUT, POST, GET");
            ow->h.emplace_back("Access-Control-Allow-Headers", "x-api-key, content-type");
            ow->h.emplace_back("Access-Control-Max-Age", "60");
            out->status_code = GRAVITY_HTTP_STATUS_NO_CONTENT;
        } else if (href == "https://app.example/303-start") {
            ow->h.emplace_back("Location", "https://other.example/landed");
            out->status_code = GRAVITY_HTTP_STATUS_SEE_OTHER;
        } else {
            if (req->method == GRAVITY_HTTP_PUT) ++st->put_calls;
            ow->h.emplace_back("Content-Type", "application/json");
            ow->h.emplace_back("Access-Control-Allow-Origin", "https://app.example");
            ow->h.emplace_back("Access-Control-Expose-Headers", "X-Exposed");
            ow->h.emplace_back("X-Exposed", "visible-val");
            ow->h.emplace_back("X-Secret", "hidden-val");
            ow->body = "{\"ok\":true}";
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        }
        for (const auto& kv : ow->h) {
            ow->views.push_back({{kv.first.data(), kv.first.size()}, {kv.second.data(), kv.second.size()}});
        }
        out->headers = ow->views.data();
        out->header_count = ow->views.size();
        out->body = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(ow->body.data()));
        out->body_len = ow->body.size();
        out->release_ctx = ow;
        out->release = [](GravityTransportResponse*, void* c) { delete static_cast<Owned*>(c); };
        return GRAVITY_OK;
    };

    int64_t mock_now = 1700000000LL;
    GravityClockPort clk{};
    clk.user_ctx = &mock_now;
    clk.monotonic_ms = [](void* c) -> uint64_t { return static_cast<uint64_t>(*static_cast<int64_t*>(c)) * 1000ULL; };
    clk.wall_epoch_sec = [](void* c) -> int64_t { return *static_cast<int64_t*>(c); };

    auto app_orig = gravity::Url::parse("https://app.example/");
    GravityPreflightCache* pcache = gravity_net_preflight_cache_create(nullptr);

    /* 1. Preflight + PreflightCache hit + Access-Control-Expose-Headers filtering */
    for (int iter = 0; iter < 2; ++iter) {
        GravityHttpRequest* req = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_request_create(
            GRAVITY_HTTP_PUT, "https://api.example/item", 24U, nullptr, &req) == GRAVITY_OK);
        gravity_net_request_set_origin(req, app_orig.handle());
        gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS, GRAVITY_CREDENTIALS_SAME_ORIGIN);
        gravity_net_request_set_clock(req, &clk);
        gravity_net_request_set_preflight_cache(req, pcache);
        GRAVITY_TEST_CHECK(gravity_net_request_append_header(req, "X-Api-Key", 9U, "k1", 2U) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_request_append_header(req, "X-Api-Key", 9U, "k2", 2U) == GRAVITY_OK);
        const uint8_t payload[] = {'p', 'u', 't'};
        GRAVITY_TEST_CHECK(gravity_net_request_set_body(req, payload, sizeof(payload)) == GRAVITY_OK);

        GravityHttpResponse* resp = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_response_type(resp) == GRAVITY_RESPONSE_CORS);
        GRAVITY_TEST_CHECK(gravity_net_response_status(resp) == GRAVITY_HTTP_STATUS_OK);
        GRAVITY_TEST_CHECK(std::string_view(gravity_net_response_status_text(resp)) == "OK");
        GRAVITY_TEST_CHECK(state.last_body == "put");

        GravityStrSpan hs{};
        GRAVITY_TEST_CHECK(gravity_net_response_get_header(resp, "X-Exposed", 9U, &hs) &&
                           std::string_view(hs.data, hs.length) == "visible-val");
        GRAVITY_TEST_CHECK(!gravity_net_response_get_header(resp, "X-Secret", 8U, &hs));
        gravity_net_response_destroy(resp);
        gravity_net_request_destroy(req);
    }
    GRAVITY_TEST_CHECK(state.opt_calls == 1 && state.put_calls == 2);
    GRAVITY_TEST_CHECK(gravity_net_preflight_cache_count(pcache) == 1U);

    /* 2. no-cors cross-origin returns OPAQUE */
    {
        GravityHttpRequest* req = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_request_create(
            GRAVITY_HTTP_GET, "https://api.example/item", 24U, nullptr, &req) == GRAVITY_OK);
        gravity_net_request_set_origin(req, app_orig.handle());
        gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_NO_CORS, GRAVITY_CREDENTIALS_OMIT);
        GravityHttpResponse* resp = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_response_type(resp) == GRAVITY_RESPONSE_OPAQUE);
        GRAVITY_TEST_CHECK(gravity_net_response_status(resp) == 0U);
        size_t bl = 99U;
        (void)gravity_net_response_body(resp, &bl);
        GRAVITY_TEST_CHECK(bl == 0U);
        GRAVITY_TEST_CHECK(gravity_net_response_header_count(resp) == 0U);
        gravity_net_response_destroy(resp);
        gravity_net_request_destroy(req);
    }

    /* 3. Redirect 303 rewrites POST->GET & cross-origin drops Authorization; redirect manual & error */
    {
        GravityHttpRequest* req = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_request_create(
            GRAVITY_HTTP_POST, "https://app.example/303-start", 29U, nullptr, &req) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_request_set_header(req, "Authorization", 13U, "Bearer x", 8U) == GRAVITY_OK);
        const uint8_t p[] = {'1', '2'};
        GRAVITY_TEST_CHECK(gravity_net_request_set_body(req, p, sizeof(p)) == GRAVITY_OK);
        GravityHttpResponse* resp = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_response_redirected(resp));
        GRAVITY_TEST_CHECK(state.last_body.empty() && state.last_auth.empty());
        gravity_net_response_destroy(resp);

        gravity_net_request_set_redirect_mode(req, GRAVITY_REDIRECT_ERROR);
        GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_ERR_SECURITY_BLOCKED);

        gravity_net_request_set_redirect_mode(req, GRAVITY_REDIRECT_MANUAL);
        GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_response_type(resp) == GRAVITY_RESPONSE_OPAQUEREDIRECT);
        gravity_net_response_destroy(resp);
        gravity_net_request_destroy(req);
    }

    gravity_net_preflight_cache_destroy(pcache);
    return 0;
}

int test_phase15_rfc_cache_cookies_psl_sri_hsts_and_csp() {
    int64_t mock_now = 1700000000LL;
    GravityClockPort clk{};
    clk.user_ctx = &mock_now;
    clk.monotonic_ms = [](void* c) -> uint64_t { return static_cast<uint64_t>(*static_cast<int64_t*>(c)) * 1000ULL; };
    clk.wall_epoch_sec = [](void* c) -> int64_t { return *static_cast<int64_t*>(c); };

    /* 1. CookieJar: PSL, __Host-, __Secure-, SameSite, Max-Age/Expires expiry */
    GRAVITY_TEST_CHECK(gravity_net_is_public_suffix("com", 3U));
    GRAVITY_TEST_CHECK(gravity_net_is_public_suffix("co.uk", 5U));
    GRAVITY_TEST_CHECK(!gravity_net_is_public_suffix("example.com", 11U));

    GravityCookieJar* jar = gravity_net_cookie_jar_create(nullptr);
    gravity_net_cookie_jar_set_clock(jar, &clk);
    auto u_https = gravity::Url::parse("https://app.example.com/root");
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, u_https.handle(), "bad=1; Domain=com", 17U, true) == GRAVITY_ERR_SECURITY_BLOCKED);
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, u_https.handle(), "__Host-k=v; Secure; Path=/", 26U, true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, u_https.handle(), "__Host-bad=v; Secure; Domain=app.example.com; Path=/", 50U, true) == GRAVITY_ERR_SECURITY_BLOCKED);
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, u_https.handle(), "s1=1; SameSite=Strict; Max-Age=10", 32U, true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_set_from_header(
        jar, u_https.handle(), "s2=2; SameSite=None; Secure", 27U, true) == GRAVITY_OK);

    auto other_site = gravity::Url::parse("https://other.org/");
    const GravityOrigin other_orig = other_site.origin();
    GravityOwnedBuffer chdr{};
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_format_header_for_context(
        jar, u_https.handle(), &other_orig, false, nullptr, &chdr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(chdr.data), chdr.length) == "s2=2");
    gravity_owned_buffer_free(&chdr);

    mock_now += 20; /* s1 (Max-Age=10) expired */
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_format_header(jar, u_https.handle(), nullptr, &chdr) == GRAVITY_OK);
    const std::string_view remain(reinterpret_cast<const char*>(chdr.data), chdr.length);
    GRAVITY_TEST_CHECK(remain.find("s1=") == std::string_view::npos);
    GRAVITY_TEST_CHECK(remain.find("__Host-k=v") != std::string_view::npos);
    gravity_owned_buffer_free(&chdr);
    gravity_net_cookie_jar_destroy(jar);

    /* 2. HTTP Cache Vary + max-age + 304 revalidation */
    struct CacheMock {
        int hits = 0;
        std::string last_inm;
    } cm{};
    GravityTransportPort cport{};
    cport.user_ctx = &cm;
    cport.execute = [](const GravityTransportRequest* req, GravityTransportResponse* out, void* ctx) -> GravityStatus {
        auto* m = static_cast<CacheMock*>(ctx);
        ++m->hits;
        for (size_t i = 0U; i < req->header_count; ++i) {
            if (std::string_view(req->headers[i].name.data, req->headers[i].name.length) == "If-None-Match") {
                m->last_inm.assign(req->headers[i].value.data, req->headers[i].value.length);
            }
        }
        struct Owned {
            std::vector<std::pair<std::string, std::string>> h;
            std::vector<GravityHttpHeaderView> views;
            std::string b;
        };
        auto* ow = new Owned();
        if (m->hits == 1) {
            ow->h.emplace_back("Cache-Control", "max-age=30");
            ow->h.emplace_back("ETag", "\"v1\"");
            ow->h.emplace_back("Vary", "Accept-Language");
            ow->h.emplace_back("X-Content-Type-Options", "nosniff");
            ow->b = "v1-body";
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else {
            ow->h.emplace_back("Cache-Control", "max-age=60");
            out->status_code = GRAVITY_HTTP_STATUS_NOT_MODIFIED;
        }
        for (const auto& kv : ow->h) {
            ow->views.push_back({{kv.first.data(), kv.first.size()}, {kv.second.data(), kv.second.size()}});
        }
        out->headers = ow->views.data();
        out->header_count = ow->views.size();
        out->body = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(ow->b.data()));
        out->body_len = ow->b.size();
        out->release_ctx = ow;
        out->release = [](GravityTransportResponse*, void* c) { delete static_cast<Owned*>(c); };
        return GRAVITY_OK;
    };

    GravityHttpCache* hcache = gravity_net_http_cache_create(nullptr);
    gravity_net_http_cache_set_clock(hcache, &clk);
    GravityHttpRequest* creq = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_request_create(
        GRAVITY_HTTP_GET, "https://cdn.example/data", 24U, nullptr, &creq) == GRAVITY_OK);
    gravity_net_request_set_session(creq, nullptr, hcache, GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN, 5U);
    gravity_net_request_set_clock(creq, &clk);
    GRAVITY_TEST_CHECK(gravity_net_request_set_header(creq, "Accept-Language", 15U, "tr", 2U) == GRAVITY_OK);

    GravityHttpResponse* cresp = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_fetch(creq, &cport, nullptr, &cresp) == GRAVITY_OK);
    gravity_net_response_destroy(cresp);
    GRAVITY_TEST_CHECK(cm.hits == 1);

    /* Fresh cache hit without transport round-trip */
    GRAVITY_TEST_CHECK(gravity_net_fetch(creq, &cport, nullptr, &cresp) == GRAVITY_OK);
    gravity_net_response_destroy(cresp);
    GRAVITY_TEST_CHECK(cm.hits == 1);

    /* Advance past max-age=30 -> 304 revalidation merges headers and keeps body */
    mock_now += 40;
    GRAVITY_TEST_CHECK(gravity_net_fetch(creq, &cport, nullptr, &cresp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(cm.hits == 2 && cm.last_inm == "\"v1\"");
    GRAVITY_TEST_CHECK(gravity_net_response_status(cresp) == GRAVITY_HTTP_STATUS_OK);
    size_t cbl = 0U;
    const uint8_t* cbb = gravity_net_response_body(cresp, &cbl);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(cbb), cbl) == "v1-body");
    gravity_net_response_destroy(cresp);
    gravity_net_request_destroy(creq);
    gravity_net_http_cache_destroy(hcache);

    /* 3. SRI SHA-256 + CSP Level 3 + HSTS + Mixed Content + Referrer Policy */
    const std::string inline_js = "alert(1)";
    /* SHA-256("alert(1)") base64 = H7sR14M2aR81tJ3w/1kN6X2Z... compute real expected in test: sha256("abc") = ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0= */
    const std::string abc = "abc";
    GRAVITY_TEST_CHECK(gravity_net_verify_integrity(
        "sha256-ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0=", 51U,
        reinterpret_cast<const uint8_t*>(abc.data()), abc.size()));
    GRAVITY_TEST_CHECK(!gravity_net_verify_integrity(
        "sha256-ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0=", 51U,
        reinterpret_cast<const uint8_t*>(inline_js.data()), inline_js.size()));

    GravityCspPolicy* csp = nullptr;
    const std::string csp_s =
        "script-src 'unsafe-inline' 'sha256-ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0=' 'unsafe-eval'; upgrade-insecure-requests";
    GRAVITY_TEST_CHECK(gravity_csp_parse(csp_s.data(), csp_s.size(), u_https.handle(), nullptr, &csp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_csp_allows_eval(csp));
    GRAVITY_TEST_CHECK(gravity_csp_has_upgrade_insecure_requests(csp));
    GRAVITY_TEST_CHECK(gravity_csp_allows_inline_ex(
        csp, GRAVITY_CSP_SCRIPT_SRC, nullptr, 0U, abc.data(), abc.size()));
    /* Per CSP3, presence of hash invalidates 'unsafe-inline' fallback! */
    GRAVITY_TEST_CHECK(!gravity_csp_allows_inline_ex(
        csp, GRAVITY_CSP_SCRIPT_SRC, nullptr, 0U, inline_js.data(), inline_js.size()));
    gravity_csp_destroy(csp);

    auto http_sub = gravity::Url::parse("http://insecure.example/x.js");
    auto http_local = gravity::Url::parse("http://localhost:8080/x.js");
    GRAVITY_TEST_CHECK(gravity_net_is_mixed_content(u_https.handle(), http_sub.handle()));
    GRAVITY_TEST_CHECK(!gravity_net_is_mixed_content(u_https.handle(), http_local.handle()));

    GravityHstsStore* hsts = gravity_net_hsts_create(nullptr);
    gravity_net_hsts_set_clock(hsts, &clk);
    auto hsts_org = gravity::Url::parse("https://secure.example/");
    GRAVITY_TEST_CHECK(gravity_net_hsts_process_header(
        hsts, hsts_org.handle(), "max-age=3600; includeSubDomains", 31U) == GRAVITY_OK);
    auto hsts_sub_http = gravity::Url::parse("http://sub.secure.example/login");
    GRAVITY_TEST_CHECK(gravity_net_hsts_should_upgrade(hsts, hsts_sub_http.handle()));
    gravity_net_hsts_destroy(hsts);

    const auto rp = gravity_net_referrer_policy_from_header("unsafe-url, same-origin", 23U);
    GRAVITY_TEST_CHECK(rp == GRAVITY_REFERRER_SAME_ORIGIN);
    auto u_ref = gravity::Url::parse("https://app.example/dir/secret?q=1#frag");
    auto u_same = gravity::Url::parse("https://app.example/other");
    auto u_cross = gravity::Url::parse("https://third.example/");
    GravityOwnedBuffer rbuf{};
    GRAVITY_TEST_CHECK(gravity_net_format_referrer(
        GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN, u_ref.handle(), u_same.handle(), nullptr, &rbuf) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(rbuf.data), rbuf.length) ==
                       "https://app.example/dir/secret?q=1");
    gravity_owned_buffer_free(&rbuf);
    GRAVITY_TEST_CHECK(gravity_net_format_referrer(
        GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN, u_ref.handle(), u_cross.handle(), nullptr, &rbuf) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(rbuf.data), rbuf.length) ==
                       "https://app.example/");
    gravity_owned_buffer_free(&rbuf);
    return 0;
}

int test_phase15_storage_persistent_sse_and_idb() {
    /* 1. Persistent storage + quota + change callback + clear/key/length */
    const std::string path = "gravity_test_storage_phase15.json";
    std::remove(path.c_str());

    struct CbLog { int events = 0; std::string last_new; } cb{};
    GravityStorageConfig cfg{};
    cfg.quota_bytes = 32U;
    cfg.on_change_ctx = &cb;
    cfg.on_change = [](const GravityOrigin*, const char*, size_t, const char*, size_t,
                       const char* nv, size_t nl, void* c) {
        auto* l = static_cast<CbLog*>(c);
        ++l->events;
        if (nv != nullptr) l->last_new.assign(nv, nl);
    };

    auto u = gravity::Url::parse("https://app.example/");
    const GravityOrigin orig = u.origin();
    GravityStatus st = GRAVITY_OK;
    GravityStorage* ps = gravity_storage_create_persistent(path.data(), path.size(), &cfg, &st);
    GRAVITY_TEST_CHECK(ps != nullptr && st == GRAVITY_OK);
    GravityStoragePort sp = gravity_storage_port(ps);
    GRAVITY_TEST_CHECK(sp.set_item(&orig, "k1", 2U, "v1", 2U, sp.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(cb.events == 1 && cb.last_new == "v1");
    GRAVITY_TEST_CHECK(sp.length(&orig, sp.user_ctx) == 1U);
    GRAVITY_TEST_CHECK(sp.set_item(&orig, "big", 3U, "this_exceeds_32_bytes_quota_easily", 34U,
                                   sp.user_ctx) == GRAVITY_ERR_BUDGET_EXCEEDED);
    gravity_storage_destroy(ps);

    /* Reopen from disk */
    GravityStorage* ps2 = gravity_storage_create_persistent(path.data(), path.size(), &cfg, &st);
    GRAVITY_TEST_CHECK(ps2 != nullptr && st == GRAVITY_OK);
    GravityStoragePort sp2 = gravity_storage_port(ps2);
    GravityOwnedBuffer got{};
    bool found = false;
    GRAVITY_TEST_CHECK(sp2.get_item(&orig, "k1", 2U, nullptr, &got, &found, sp2.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(found && std::string_view(reinterpret_cast<const char*>(got.data), got.length) == "v1");
    gravity_owned_buffer_free(&got);
    GRAVITY_TEST_CHECK(sp2.clear(&orig, sp2.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(sp2.length(&orig, sp2.user_ctx) == 0U);
    gravity_storage_destroy(ps2);
    std::remove(path.c_str());

    /* 2. Incremental SSE parser */
    struct SseCollect {
        int count = 0;
        std::string last_type;
        std::string last_data;
        std::string last_id;
        int64_t retry = -1;
    } sse{};
    GravitySseParser* parser = gravity_sse_parser_create(
        [](const GravitySseEvent* ev, void* ctx) {
            auto* s = static_cast<SseCollect*>(ctx);
            ++s->count;
            s->last_type.assign(ev->event_type.data, ev->event_type.length);
            s->last_data.assign(ev->data.data, ev->data.length);
            s->last_id.assign(ev->last_event_id.data, ev->last_event_id.length);
            s->retry = ev->retry_ms;
        },
        &sse, nullptr);
    const std::string_view chunk1 = "\xEF\xBB\xBF:ping\r\nevent: update\rid: 42\ndata: line1\n";
    const std::string_view chunk2 = "data: line2\nretry: 1500\n\n";
    GRAVITY_TEST_CHECK(gravity_sse_parser_feed(
        parser, reinterpret_cast<const uint8_t*>(chunk1.data()), chunk1.size()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(sse.count == 0);
    GRAVITY_TEST_CHECK(gravity_sse_parser_feed(
        parser, reinterpret_cast<const uint8_t*>(chunk2.data()), chunk2.size()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(sse.count == 1 && sse.last_type == "update" &&
                       sse.last_data == "line1\nline2" && sse.last_id == "42" && sse.retry == 1500);
    gravity_sse_parser_destroy(parser);

    /* 3. Memory IndexedDB Port */
    GravityMemoryIndexedDb* idb = gravity_indexeddb_create_memory(nullptr);
    GravityIndexedDbPort ip = gravity_indexeddb_memory_port(idb);
    void* db = nullptr;
    GRAVITY_TEST_CHECK(ip.open(&orig, "appdb", 5U, 1U, &db, ip.port_ctx) == GRAVITY_OK && db != nullptr);
    const uint8_t val[] = {1U, 2U, 3U, 4U};
    GRAVITY_TEST_CHECK(ip.put(db, "items", 5U, "r1", 2U, val, sizeof(val), ip.port_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(ip.count(db, "items", 5U, ip.port_ctx) == 1U);
    GravityOwnedBuffer idb_val{};
    bool idb_found = false;
    GRAVITY_TEST_CHECK(ip.get(db, "items", 5U, "r1", 2U, nullptr, &idb_val, &idb_found, ip.port_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(idb_found && idb_val.length == 4U);
    gravity_owned_buffer_free(&idb_val);
    GRAVITY_TEST_CHECK(ip.del(db, "items", 5U, "r1", 2U, ip.port_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(ip.count(db, "items", 5U, ip.port_ctx) == 0U);
    ip.close(db, ip.port_ctx);
    gravity_indexeddb_destroy(idb);
    return 0;
}

int test_phase25_http2_binary_frame_and_hpack() {
    const GravityHttpHeaderView hdrs[] = {
        {GravityStrSpan{":method", 7U}, GravityStrSpan{"GET", 3U}},
        {GravityStrSpan{":scheme", 7U}, GravityStrSpan{"https", 5U}},
        {GravityStrSpan{":path", 5U}, GravityStrSpan{"/index.html", 11U}},
        {GravityStrSpan{"user-agent", 10U}, GravityStrSpan{"Gravity/1.0", 11U}},
        {GravityStrSpan{"x-custom-id", 11U}, GravityStrSpan{"42", 2U}},
    };
    GravityOwnedBuffer hpack{};
    GRAVITY_TEST_CHECK(gravity_net_h2_encode_headers(hdrs, 5U, nullptr, &hpack) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(hpack.data != nullptr && hpack.length > 0U && hpack.length < 48U);

    GravityHttp2Frame frame{};
    frame.length = static_cast<uint32_t>(hpack.length);
    frame.type = static_cast<uint8_t>(GRAVITY_H2_FRAME_HEADERS);
    frame.flags = static_cast<uint8_t>(GRAVITY_H2_FLAG_END_HEADERS | GRAVITY_H2_FLAG_END_STREAM);
    frame.stream_id = 3U;
    frame.payload = hpack.data;

    GravityOwnedBuffer wire{};
    GRAVITY_TEST_CHECK(gravity_net_h2_encode_frame(&frame, nullptr, &wire) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(wire.length == static_cast<size_t>(GRAVITY_HTTP2_FRAME_HEADER_LEN) + hpack.length);

    GravityHttp2Frame dec{};
    size_t consumed = 0U;
    GRAVITY_TEST_CHECK(gravity_net_h2_decode_frame(wire.data, wire.length, &dec, &consumed) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(consumed == wire.length);
    GRAVITY_TEST_CHECK(dec.type == static_cast<uint8_t>(GRAVITY_H2_FRAME_HEADERS));
    GRAVITY_TEST_CHECK(dec.stream_id == 3U && dec.length == hpack.length);

    GravityHttpHeaderView* dec_hdrs = nullptr;
    size_t dec_cnt = 0U;
    GravityOwnedBuffer arena{};
    GRAVITY_TEST_CHECK(gravity_net_h2_decode_headers(dec.payload, dec.length, nullptr,
                                                     &dec_hdrs, &dec_cnt, &arena) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(dec_cnt == 5U && dec_hdrs != nullptr);
    GRAVITY_TEST_CHECK(std::string_view(dec_hdrs[0].value.data, dec_hdrs[0].value.length) == "GET");
    GRAVITY_TEST_CHECK(std::string_view(dec_hdrs[1].value.data, dec_hdrs[1].value.length) == "https");
    GRAVITY_TEST_CHECK(std::string_view(dec_hdrs[2].value.data, dec_hdrs[2].value.length) == "/index.html");
    GRAVITY_TEST_CHECK(std::string_view(dec_hdrs[3].value.data, dec_hdrs[3].value.length) == "Gravity/1.0");
    GRAVITY_TEST_CHECK(std::string_view(dec_hdrs[4].name.data, dec_hdrs[4].name.length) == "x-custom-id");
    GRAVITY_TEST_CHECK(std::string_view(dec_hdrs[4].value.data, dec_hdrs[4].value.length) == "42");

    gravity_free_aligned(gravity_default_allocator(), dec_hdrs,
                         dec_cnt * sizeof(GravityHttpHeaderView), alignof(GravityHttpHeaderView));
    gravity_owned_buffer_free(&arena);
    gravity_owned_buffer_free(&wire);
    gravity_owned_buffer_free(&hpack);
    return 0;
}

int test_s3_rfc9111_vary_swr_nostore_and_cors_cache() {
    int64_t mock_now = 1700000000LL;
    GravityClockPort clk{};
    clk.user_ctx = &mock_now;
    clk.monotonic_ms = [](void* c) -> uint64_t {
        return static_cast<uint64_t>(*static_cast<int64_t*>(c)) * 1000ULL;
    };
    clk.wall_epoch_sec = [](void* c) -> int64_t { return *static_cast<int64_t*>(c); };

    struct Rfc9111Mock {
        int vary_hits = 0;
        int swr_hits = 0;
        int mr_swr_hits = 0;
        int nostore_hits = 0;
        int smaxage_hits = 0;
        int vary_star_hits = 0;
        int priv_cors_hits = 0;
        int vary_origin_hits = 0;
        std::string last_inm;
        bool return_304_nostore = false;
    } st{};

    GravityTransportPort port{};
    port.user_ctx = &st;
    port.execute = [](const GravityTransportRequest* req, GravityTransportResponse* out, void* ctx) -> GravityStatus {
        auto* m = static_cast<Rfc9111Mock*>(ctx);
        const GravityStrSpan hsp = gravity_url_href(req->url);
        const std::string href(hsp.data != nullptr ? hsp.data : "", hsp.length);

        auto get_req_hdr = [&](std::string_view name) -> std::string {
            for (size_t i = 0U; i < req->header_count; ++i) {
                const std::string_view n(req->headers[i].name.data, req->headers[i].name.length);
                if (n.size() == name.size()) {
                    bool eq = true;
                    for (size_t k = 0U; k < n.size(); ++k) {
                        char a = n[k];
                        char b = name[k];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
                        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
                        if (a != b) { eq = false; break; }
                    }
                    if (eq) return std::string(req->headers[i].value.data, req->headers[i].value.length);
                }
            }
            return {};
        };

        struct Owned {
            std::vector<std::pair<std::string, std::string>> h;
            std::vector<GravityHttpHeaderView> views;
            std::string b;
        };
        auto* ow = new Owned();

        const std::string inm = get_req_hdr("If-None-Match");
        if (!inm.empty()) m->last_inm = inm;

        if (href == "https://cache.test/vary-lang") {
            ++m->vary_hits;
            const std::string lang = get_req_hdr("Accept-Language");
            ow->h.emplace_back("Cache-Control", "max-age=60");
            ow->h.emplace_back("Vary", "Accept-Language");
            ow->b = "lang=" + lang + "#" + std::to_string(m->vary_hits);
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else if (href == "https://cache.test/swr") {
            ++m->swr_hits;
            if (inm == "\"swr-v1\"") {
                if (m->return_304_nostore) {
                    ow->h.emplace_back("Cache-Control", "no-store");
                } else {
                    ow->h.emplace_back("Cache-Control", "max-age=10, stale-while-revalidate=20");
                }
                ow->h.emplace_back("ETag", "\"swr-v1\"");
                out->status_code = GRAVITY_HTTP_STATUS_NOT_MODIFIED;
            } else {
                ow->h.emplace_back("Cache-Control", "max-age=10, stale-while-revalidate=20");
                ow->h.emplace_back("ETag", "\"swr-v1\"");
                ow->b = "swr-body-" + std::to_string(m->swr_hits);
                out->status_code = GRAVITY_HTTP_STATUS_OK;
            }
        } else if (href == "https://cache.test/mr-swr") {
            ++m->mr_swr_hits;
            ow->h.emplace_back("Cache-Control", "max-age=10, must-revalidate, stale-while-revalidate=20");
            ow->h.emplace_back("ETag", "\"mr-1\"");
            ow->b = "mr-body-" + std::to_string(m->mr_swr_hits);
            out->status_code = static_cast<uint16_t>(
                (inm == "\"mr-1\"") ? GRAVITY_HTTP_STATUS_NOT_MODIFIED : GRAVITY_HTTP_STATUS_OK);
        } else if (href == "https://cache.test/multi-nostore") {
            ++m->nostore_hits;
            ow->h.emplace_back("Cache-Control", "max-age=120");
            ow->h.emplace_back("Cache-Control", "no-store");
            ow->b = "secret-" + std::to_string(m->nostore_hits);
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else if (href == "https://cache.test/smaxage") {
            ++m->smaxage_hits;
            ow->h.emplace_back("Cache-Control", "max-age=10, s-maxage=3600");
            ow->b = "priv-" + std::to_string(m->smaxage_hits);
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else if (href == "https://cache.test/vary-star") {
            ++m->vary_star_hits;
            ow->h.emplace_back("Cache-Control", "max-age=60");
            ow->h.emplace_back("Vary", "*");
            ow->b = "star-" + std::to_string(m->vary_star_hits);
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else if (href == "https://api.test/priv-no-vary") {
            ++m->priv_cors_hits;
            ow->h.emplace_back("Cache-Control", "max-age=60");
            ow->h.emplace_back("Access-Control-Allow-Origin", "https://good.example");
            ow->b = "good-only";
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else if (href == "https://api.test/vary-origin") {
            ++m->vary_origin_hits;
            const std::string orig = get_req_hdr("Origin");
            ow->h.emplace_back("Cache-Control", "max-age=60");
            ow->h.emplace_back("Vary", "Origin");
            ow->h.emplace_back("Access-Control-Allow-Origin", orig);
            ow->b = "for=" + orig;
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        } else {
            out->status_code = GRAVITY_HTTP_STATUS_OK;
        }

        for (const auto& kv : ow->h) {
            ow->views.push_back({{kv.first.data(), kv.first.size()}, {kv.second.data(), kv.second.size()}});
        }
        out->headers = ow->views.data();
        out->header_count = ow->views.size();
        out->body = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(ow->b.data()));
        out->body_len = ow->b.size();
        out->release_ctx = ow;
        out->release = [](GravityTransportResponse*, void* c) { delete static_cast<Owned*>(c); };
        return GRAVITY_OK;
    };

    GravityHttpCache* cache = gravity_net_http_cache_create(nullptr);
    gravity_net_http_cache_set_clock(cache, &clk);

    auto fetch_get = [&](std::string_view url,
                         std::string_view hdr_name,
                         std::string_view hdr_val,
                         std::string& out_body) -> GravityStatus {
        GravityHttpRequest* req = nullptr;
        if (gravity_net_request_create(GRAVITY_HTTP_GET, url.data(), url.size(), nullptr, &req) != GRAVITY_OK) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        gravity_net_request_set_session(req, nullptr, cache, GRAVITY_REFERRER_NO_REFERRER, 3U);
        gravity_net_request_set_clock(req, &clk);
        if (!hdr_name.empty()) {
            (void)gravity_net_request_set_header(req, hdr_name.data(), hdr_name.size(),
                                                 hdr_val.data(), hdr_val.size());
        }
        GravityHttpResponse* resp = nullptr;
        const GravityStatus rc = gravity_net_fetch(req, &port, nullptr, &resp);
        if (rc == GRAVITY_OK && resp != nullptr) {
            size_t bl = 0U;
            const uint8_t* bp = gravity_net_response_body(resp, &bl);
            out_body.assign(bp != nullptr ? reinterpret_cast<const char*>(bp) : "", bl);
            gravity_net_response_destroy(resp);
        }
        gravity_net_request_destroy(req);
        return rc;
    };

    /* 1. Multi-variant Vary: Accept-Language keeps BOTH "en" and "tr" cached without clobbering */
    std::string b;
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-lang", "Accept-Language", "en", b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "lang=en#1");
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-lang", "Accept-Language", "tr", b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "lang=tr#2");
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-lang", "Accept-Language", "  en  ", b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "lang=en#1" && st.vary_hits == 2);
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-lang", "Accept-Language", "tr", b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "lang=tr#2" && st.vary_hits == 2);

    /* 1b. RFC 9111 §4.4 POST invalidates ALL stored variants of /vary-lang */
    {
        GravityHttpRequest* preq = nullptr;
        constexpr std::string_view kVaryUrl = "https://cache.test/vary-lang";
        GRAVITY_TEST_CHECK(gravity_net_request_create(
            GRAVITY_HTTP_POST, kVaryUrl.data(), kVaryUrl.size(), nullptr, &preq) == GRAVITY_OK);
        gravity_net_request_set_session(preq, nullptr, cache, GRAVITY_REFERRER_NO_REFERRER, 3U);
        gravity_net_request_set_clock(preq, &clk);
        GravityHttpResponse* presp = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_fetch(preq, &port, nullptr, &presp) == GRAVITY_OK);
        gravity_net_response_destroy(presp);
        gravity_net_request_destroy(preq);
    }
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-lang", "Accept-Language", "en", b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.vary_hits == 4); /* POST was hit #3, re-GET is hit #4 */

    /* 2. RFC 5861 stale-while-revalidate + 304 no-store eviction */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/swr", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "swr-body-1" && st.swr_hits == 1);
    mock_now += 15; /* Stale (15 >= 10), within SWR window (15 < 10 + 20) -> served without wire hit */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/swr", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "swr-body-1" && st.swr_hits == 1);
    /* Request Cache-Control: no-cache bypasses SWR and forces conditional revalidation */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/swr", "Cache-Control", "no-cache", b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "swr-body-1" && st.swr_hits == 2 && st.last_inm == "\"swr-v1\"");
    /* Advance past SWR window (35 >= 30) and return 304 + Cache-Control: no-store -> evicts cache! */
    mock_now += 35;
    st.return_304_nostore = true;
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/swr", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "swr-body-1" && st.swr_hits == 3);
    /* Next fetch MUST be a fresh 200 wire miss because 304 no-store evicted the entry */
    st.return_304_nostore = false;
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/swr", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(b == "swr-body-4" && st.swr_hits == 4);

    /* 3. must-revalidate strictly overrides stale-while-revalidate */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/mr-swr", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.mr_swr_hits == 1);
    mock_now += 15;
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/mr-swr", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.mr_swr_hits == 2);

    /* 4. Multi-header Cache-Control: max-age=120 + Cache-Control: no-store is NEVER cached */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/multi-nostore", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/multi-nostore", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.nostore_hits == 2 && b == "secret-2");

    /* 5. RFC 9111 §5.2.2.10: private cache ignores s-maxage=3600 and respects max-age=10 */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/smaxage", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.smaxage_hits == 1);
    mock_now += 15;
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/smaxage", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.smaxage_hits == 2);

    /* 6. Vary: * is NEVER cached */
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-star", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fetch_get("https://cache.test/vary-star", {}, {}, b) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(st.vary_star_hits == 2);

    /* 7. Cross-origin CORS cache-hit isolation + Vary: Origin multi-variant isolation */
    auto good_orig = gravity::Url::parse("https://good.example/");
    auto evil_orig = gravity::Url::parse("https://evil.example/");
    auto cors_fetch = [&](std::string_view url, const gravity::Url& orig_u, std::string& out_b) -> GravityStatus {
        GravityHttpRequest* req = nullptr;
        if (gravity_net_request_create(GRAVITY_HTTP_GET, url.data(), url.size(), nullptr, &req) != GRAVITY_OK) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        gravity_net_request_set_origin(req, orig_u.handle());
        gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS, GRAVITY_CREDENTIALS_OMIT);
        gravity_net_request_set_session(req, nullptr, cache, GRAVITY_REFERRER_NO_REFERRER, 3U);
        gravity_net_request_set_clock(req, &clk);
        GravityHttpResponse* resp = nullptr;
        const GravityStatus rc = gravity_net_fetch(req, &port, nullptr, &resp);
        if (rc == GRAVITY_OK && resp != nullptr) {
            size_t bl = 0U;
            const uint8_t* bp = gravity_net_response_body(resp, &bl);
            out_b.assign(bp != nullptr ? reinterpret_cast<const char*>(bp) : "", bl);
            gravity_net_response_destroy(resp);
        }
        gravity_net_request_destroy(req);
        return rc;
    };
    /* Cached response for good.example MUST NOT leak to evil.example on cache hit! */
    GRAVITY_TEST_CHECK(cors_fetch("https://api.test/priv-no-vary", good_orig, b) == GRAVITY_OK && b == "good-only");
    GRAVITY_TEST_CHECK(cors_fetch("https://api.test/priv-no-vary", evil_orig, b) == GRAVITY_ERR_SECURITY_BLOCKED);
    /* Vary: Origin caches each origin's CORS response cleanly and independently */
    GRAVITY_TEST_CHECK(cors_fetch("https://api.test/vary-origin", good_orig, b) == GRAVITY_OK &&
                       b == "for=https://good.example");
    GRAVITY_TEST_CHECK(cors_fetch("https://api.test/vary-origin", evil_orig, b) == GRAVITY_OK &&
                       b == "for=https://evil.example");
    GRAVITY_TEST_CHECK(cors_fetch("https://api.test/vary-origin", good_orig, b) == GRAVITY_OK &&
                       b == "for=https://good.example" && st.vary_origin_hits == 2);

    gravity_net_http_cache_destroy(cache);
    return 0;
}

int test_s3_csp3_nonce_hash_multipolicy_and_cors_hardening() {
    auto self_u = gravity::Url::parse("https://app.example/index.html");

    /* 1. CSP3 comma-separated multi-policy intersection (logical AND) */
    {
        const std::string hdr = "default-src 'self' https://cdn.example, default-src 'self'";
        GravityCspPolicy* csp = nullptr;
        GRAVITY_TEST_CHECK(gravity_csp_parse(hdr.data(), hdr.size(), self_u.handle(), nullptr, &csp) == GRAVITY_OK);
        auto ok_u = gravity::Url::parse("https://app.example/a.js");
        auto blocked_u = gravity::Url::parse("https://cdn.example/a.js");
        GRAVITY_TEST_CHECK(gravity_csp_allows_url(csp, GRAVITY_CSP_SCRIPT_SRC, ok_u.handle()));
        GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_SCRIPT_SRC, blocked_u.handle()));
        gravity_csp_destroy(csp);
    }

    /* 2. CSP3 nonce validation, 'none' ordering, SHA-384/512, malformed base64 padding, strict-dynamic */
    {
        const std::string hdr =
            "script-src 'none' 'NONCE-AbCd1234==' 'sha256-ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0='; "
            "style-src 'unsafe-inline' 'nonce-bad!chars' 'sha256-AAAA==='";
        GravityCspPolicy* csp = nullptr;
        GRAVITY_TEST_CHECK(gravity_csp_parse(hdr.data(), hdr.size(), self_u.handle(), nullptr, &csp) == GRAVITY_OK);
        /* 'none' alongside valid nonce does not short-circuit valid nonce; nonce value is case-sensitive */
        GRAVITY_TEST_CHECK(gravity_csp_allows_inline(csp, GRAVITY_CSP_SCRIPT_SRC, "AbCd1234==", 10U));
        GRAVITY_TEST_CHECK(!gravity_csp_allows_inline(csp, GRAVITY_CSP_SCRIPT_SRC, "abcd1234==", 10U));
        GRAVITY_TEST_CHECK(gravity_csp_allows_inline_ex(csp, GRAVITY_CSP_SCRIPT_SRC, nullptr, 0U, "abc", 3U));
        /* Invalid nonce/hash expressions in style-src do NOT disable 'unsafe-inline' */
        GRAVITY_TEST_CHECK(gravity_csp_allows_inline(csp, GRAVITY_CSP_STYLE_SRC, nullptr, 0U));
        gravity_csp_destroy(csp);

        const std::string sd_hdr = "script-src 'strict-dynamic' 'nonce-ValidN1' https://cdn.example";
        GRAVITY_TEST_CHECK(gravity_csp_parse(sd_hdr.data(), sd_hdr.size(), self_u.handle(), nullptr, &csp) == GRAVITY_OK);
        auto cdn_js = gravity::Url::parse("https://cdn.example/app.js");
        GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_SCRIPT_SRC, cdn_js.handle()));
        GRAVITY_TEST_CHECK(gravity_csp_allows_inline(csp, GRAVITY_CSP_SCRIPT_SRC, "ValidN1", 7U));
        gravity_csp_destroy(csp);
    }

    /* 3. CSP3 host wildcard, default-port enforcement, scheme upgrade, and '*' javascript: rejection */
    {
        const std::string hdr =
            "img-src *.media.example; connect-src https://api.example http://up.example; font-src *";
        GravityCspPolicy* csp = nullptr;
        GRAVITY_TEST_CHECK(gravity_csp_parse(hdr.data(), hdr.size(), self_u.handle(), nullptr, &csp) == GRAVITY_OK);
        auto apex_img = gravity::Url::parse("https://media.example/a.png");
        auto sub_img = gravity::Url::parse("https://cdn.media.example/a.png");
        auto api_def = gravity::Url::parse("https://api.example/v1");
        auto api_port = gravity::Url::parse("https://api.example:8443/v1");
        auto up_https = gravity::Url::parse("https://up.example/v1");
        auto down_http = gravity::Url::parse("http://api.example/v1");
        auto js_uri = gravity::Url::parse("javascript:alert(1)");
        GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_IMG_SRC, apex_img.handle()));
        GRAVITY_TEST_CHECK(gravity_csp_allows_url(csp, GRAVITY_CSP_IMG_SRC, sub_img.handle()));
        GRAVITY_TEST_CHECK(gravity_csp_allows_url(csp, GRAVITY_CSP_CONNECT_SRC, api_def.handle()));
        GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_CONNECT_SRC, api_port.handle()));
        GRAVITY_TEST_CHECK(gravity_csp_allows_url(csp, GRAVITY_CSP_CONNECT_SRC, up_https.handle()));
        GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_CONNECT_SRC, down_http.handle()));
        GRAVITY_TEST_CHECK(!gravity_csp_allows_url(csp, GRAVITY_CSP_FONT_SRC, js_uri.handle()));
        gravity_csp_destroy(csp);
    }

    /* 4. Fetch §4.9 strict CORS ACAO exact origin, case-sensitive ACAC, and Authorization preflight rule */
    {
        auto orig_u = gravity::Url::parse("https://app.example/");
        auto targ_u = gravity::Url::parse("https://api.example/data");
        const GravityOrigin orig = orig_u.origin();

        /* Trailing slash, path, duplicate ACAO, and uppercase ACAC "TRUE" MUST all be rejected */
        GRAVITY_TEST_CHECK(gravity_net_validate_cors(
            &orig, targ_u.handle(), GRAVITY_CREDENTIALS_OMIT, "https://app.example/", 20U, nullptr, 0U) ==
            GRAVITY_ERR_SECURITY_BLOCKED);
        GRAVITY_TEST_CHECK(gravity_net_validate_cors(
            &orig, targ_u.handle(), GRAVITY_CREDENTIALS_OMIT, "https://app.example/evil", 24U, nullptr, 0U) ==
            GRAVITY_ERR_SECURITY_BLOCKED);
        GRAVITY_TEST_CHECK(gravity_net_validate_cors(
            &orig, targ_u.handle(), GRAVITY_CREDENTIALS_OMIT,
            "https://app.example, https://other.example", 42U, nullptr, 0U) ==
            GRAVITY_ERR_SECURITY_BLOCKED);
        GRAVITY_TEST_CHECK(gravity_net_validate_cors(
            &orig, targ_u.handle(), GRAVITY_CREDENTIALS_INCLUDE,
            "https://app.example", 19U, "TRUE", 4U) == GRAVITY_ERR_SECURITY_BLOCKED);

        /* Oversized safelisted Accept header (>128 bytes) requires CORS preflight */
        GravityHttpRequest* big_req = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_request_create(
            GRAVITY_HTTP_GET, "https://api.example/data", 24U, nullptr, &big_req) == GRAVITY_OK);
        const std::string long_accept(140U, 'a');
        GRAVITY_TEST_CHECK(gravity_net_request_set_header(
            big_req, "Accept", 6U, long_accept.data(), long_accept.size()) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_net_request_requires_cors_preflight(big_req));
        gravity_net_request_destroy(big_req);

        /* Preflight with ACAH: '*' MUST still reject Authorization header */
        GravityTransportPort pf_port{};
        pf_port.execute = [](const GravityTransportRequest* req, GravityTransportResponse* out, void*) -> GravityStatus {
            static GravityHttpHeaderView kPfHdrs[] = {
                {{"Access-Control-Allow-Origin", 27U}, {"*", 1U}},
                {{"Access-Control-Allow-Headers", 28U}, {"*", 1U}},
                {{"Access-Control-Max-Age", 22U}, {"60", 2U}},
            };
            std::memset(out, 0, sizeof(*out));
            out->status_code = static_cast<uint16_t>(
                (req->method == GRAVITY_HTTP_OPTIONS)
                    ? GRAVITY_HTTP_STATUS_NO_CONTENT
                    : GRAVITY_HTTP_STATUS_OK);
            out->headers = kPfHdrs;
            out->header_count = 3U;
            return GRAVITY_OK;
        };
        GravityHttpRequest* auth_req = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_request_create(
            GRAVITY_HTTP_GET, "https://api.example/data", 24U, nullptr, &auth_req) == GRAVITY_OK);
        gravity_net_request_set_origin(auth_req, orig_u.handle());
        gravity_net_request_set_mode(auth_req, GRAVITY_FETCH_MODE_CORS, GRAVITY_CREDENTIALS_OMIT);
        GRAVITY_TEST_CHECK(gravity_net_request_set_header(
            auth_req, "Authorization", 13U, "Bearer tok", 10U) == GRAVITY_OK);
        GravityHttpResponse* auth_resp = nullptr;
        GRAVITY_TEST_CHECK(gravity_net_fetch(auth_req, &pf_port, nullptr, &auth_resp) ==
                           GRAVITY_ERR_SECURITY_BLOCKED);
        gravity_net_request_destroy(auth_req);
    }

    /* 7. RFC 6265 §5.2.2 Cookie Max-Age leading-zero & invalid-token regression checks */
    {
        GravityCookieJar* jar = gravity_net_cookie_jar_create(nullptr);
        GRAVITY_TEST_CHECK(jar != nullptr);
        auto ck_url = gravity::Url::parse("https://cookie-s3.example/app");
        GRAVITY_TEST_CHECK(ck_url.valid());
        auto read_cookie_hdr = [&]() -> std::string {
            GravityOwnedBuffer out{};
            if (gravity_net_cookie_jar_format_header(jar, ck_url.handle(), nullptr, &out) !=
                GRAVITY_OK) {
                return {};
            }
            std::string s(out.data != nullptr ? reinterpret_cast<const char*>(out.data) : "",
                          out.length);
            gravity_owned_buffer_free(&out);
            return s;
        };
        auto set_ck = [&](std::string_view sv) {
            return gravity_net_cookie_jar_set_from_header(jar, ck_url.handle(), sv.data(), sv.size(), true);
        };

        /* Positive leading-zero Max-Age=05 must store cookie (NOT delete it). */
        GRAVITY_TEST_CHECK(set_ck("lz=keep; Max-Age=05") == GRAVITY_OK);
        GRAVITY_TEST_CHECK(read_cookie_hdr().find("lz=keep") != std::string::npos);

        /* Invalid Max-Age=abc and Max-Age=-abc must be ignored so Expires still takes effect. */
        GRAVITY_TEST_CHECK(set_ck("bad1=v1; Max-Age=abc; Expires=Wed, 31 Dec 2036 23:59:59 GMT") ==
                           GRAVITY_OK);
        GRAVITY_TEST_CHECK(set_ck("bad2=v2; Max-Age=-abc; Expires=Wed, 31 Dec 2036 23:59:59 GMT") ==
                           GRAVITY_OK);
        const std::string after_bad = read_cookie_hdr();
        GRAVITY_TEST_CHECK(after_bad.find("bad1=v1") != std::string::npos);
        GRAVITY_TEST_CHECK(after_bad.find("bad2=v2") != std::string::npos);

        /* Valid positive Max-Age overrides an earlier past Expires. */
        GRAVITY_TEST_CHECK(set_ck("prec=ok; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=05") ==
                           GRAVITY_OK);
        GRAVITY_TEST_CHECK(read_cookie_hdr().find("prec=ok") != std::string::npos);

        /* Max-Age=0 and Max-Age=-1 delete existing cookies. */
        GRAVITY_TEST_CHECK(set_ck("lz=gone; Max-Age=0") == GRAVITY_OK);
        GRAVITY_TEST_CHECK(set_ck("prec=gone; Max-Age=-1") == GRAVITY_OK);
        const std::string after_del = read_cookie_hdr();
        GRAVITY_TEST_CHECK(after_del.find("lz=") == std::string::npos);
        GRAVITY_TEST_CHECK(after_del.find("prec=") == std::string::npos);
        gravity_net_cookie_jar_destroy(jar);
    }
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_forbidden_headers_and_methods);
    GRAVITY_RUN_TEST(test_mime_sniffing_and_cors);
    GRAVITY_RUN_TEST(test_csp_and_memory_fetch);
    GRAVITY_RUN_TEST(test_redirects_cookies_cache_and_storage);
    GRAVITY_RUN_TEST(test_phase15_redirects_body_cors_preflight_cache);
    GRAVITY_RUN_TEST(test_phase15_rfc_cache_cookies_psl_sri_hsts_and_csp);
    GRAVITY_RUN_TEST(test_phase15_storage_persistent_sse_and_idb);
    GRAVITY_RUN_TEST(test_phase25_http2_binary_frame_and_hpack);
    GRAVITY_RUN_TEST(test_s3_rfc9111_vary_swr_nostore_and_cors_cache);
    GRAVITY_RUN_TEST(test_s3_csp3_nonce_hash_multipolicy_and_cors_hardening);
    GRAVITY_TEST_SUMMARY();
}
