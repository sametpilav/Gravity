#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <string>
#include <string_view>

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

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_forbidden_headers_and_methods);
    GRAVITY_RUN_TEST(test_mime_sniffing_and_cors);
    GRAVITY_RUN_TEST(test_csp_and_memory_fetch);
    GRAVITY_RUN_TEST(test_redirects_cookies_cache_and_storage);
    GRAVITY_TEST_SUMMARY();
}
