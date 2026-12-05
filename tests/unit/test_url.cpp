#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <string>
#include <string_view>

namespace {

std::string_view sv(GravityStrSpan span) {
    return span.data != nullptr ? std::string_view{span.data, span.length} : std::string_view{};
}

int test_url_basic_and_default_ports() {
    auto u = gravity::Url::parse("HTTPS://User:Pass@Example.COM:443/a/./b/../c?x=1&y=2#frag");
    GRAVITY_TEST_CHECK(u.valid());
    GRAVITY_TEST_CHECK(u.is_special());
    GRAVITY_TEST_CHECK(u.scheme() == "https");
    GRAVITY_TEST_CHECK(u.username() == "User");
    GRAVITY_TEST_CHECK(u.password() == "Pass");
    GRAVITY_TEST_CHECK(u.hostname() == "example.com");
    GRAVITY_TEST_CHECK(u.host() == "example.com");
    GRAVITY_TEST_CHECK(u.port() == GRAVITY_URL_DEFAULT_PORT_NONE);
    GRAVITY_TEST_CHECK(u.pathname() == "/a/c");
    GRAVITY_TEST_CHECK(u.search() == "?x=1&y=2");
    GRAVITY_TEST_CHECK(u.hash() == "#frag");
    GRAVITY_TEST_CHECK(u.href() == "https://User:Pass@example.com/a/c?x=1&y=2#frag");

    auto u_custom = gravity::Url::parse("http://example.com:8080");
    GRAVITY_TEST_CHECK(u_custom.valid());
    GRAVITY_TEST_CHECK(u_custom.port() == 8080U);
    GRAVITY_TEST_CHECK(u_custom.host() == "example.com:8080");
    GRAVITY_TEST_CHECK(u_custom.pathname() == "/");
    return 0;
}

int test_url_ipv4_and_ipv6() {
    auto v4_hex = gravity::Url::parse("http://0x7f.0.0.1/path");
    GRAVITY_TEST_CHECK(v4_hex.valid());
    GRAVITY_TEST_CHECK(v4_hex.hostname() == "127.0.0.1");
    GRAVITY_TEST_CHECK(v4_hex.pathname() == "/path");

    auto v4_octal = gravity::Url::parse("http://0177.0.0.01/");
    GRAVITY_TEST_CHECK(v4_octal.valid());
    GRAVITY_TEST_CHECK(v4_octal.hostname() == "127.0.0.1");

    auto v4_single = gravity::Url::parse("http://2130706433/");
    GRAVITY_TEST_CHECK(v4_single.valid());
    GRAVITY_TEST_CHECK(v4_single.hostname() == "127.0.0.1");

    auto v6 = gravity::Url::parse("https://[2001:0db8:0000:0000:0000:ff00:0042:8329]:8443/v6");
    GRAVITY_TEST_CHECK(v6.valid());
    GRAVITY_TEST_CHECK(v6.hostname() == "[2001:db8::ff00:42:8329]");
    GRAVITY_TEST_CHECK(v6.port() == 8443U);
    GRAVITY_TEST_CHECK(v6.host() == "[2001:db8::ff00:42:8329]:8443");

    auto v6_loopback = gravity::Url::parse("http://[0:0:0:0:0:0:0:1]/");
    GRAVITY_TEST_CHECK(v6_loopback.valid());
    GRAVITY_TEST_CHECK(v6_loopback.hostname() == "[::1]");
    return 0;
}

int test_url_relative_resolution() {
    auto base = gravity::Url::parse("https://example.org/dir/sub/page.html?old=1#h");
    GRAVITY_TEST_CHECK(base.valid());

    auto rel1 = base.resolve("../img/logo.png");
    GRAVITY_TEST_CHECK(rel1.valid());
    GRAVITY_TEST_CHECK(rel1.href() == "https://example.org/dir/img/logo.png");

    auto rel2 = base.resolve("/root?a=b");
    GRAVITY_TEST_CHECK(rel2.valid());
    GRAVITY_TEST_CHECK(rel2.href() == "https://example.org/root?a=b");

    auto rel3 = base.resolve("//cdn.example.org:443/app.js");
    GRAVITY_TEST_CHECK(rel3.valid());
    GRAVITY_TEST_CHECK(rel3.href() == "https://cdn.example.org/app.js");

    auto rel4 = base.resolve("#section2");
    GRAVITY_TEST_CHECK(rel4.valid());
    GRAVITY_TEST_CHECK(rel4.href() == "https://example.org/dir/sub/page.html?old=1#section2");

    auto rel5 = base.resolve("?new=2");
    GRAVITY_TEST_CHECK(rel5.valid());
    GRAVITY_TEST_CHECK(rel5.href() == "https://example.org/dir/sub/page.html?new=2");
    return 0;
}

int test_url_origins_and_errors() {
    auto a = gravity::Url::parse("https://Site.example:443/one");
    auto b = gravity::Url::parse("https://site.example/two");
    auto c = gravity::Url::parse("http://site.example/two");
    auto d = gravity::Url::parse("about:blank");

    GRAVITY_TEST_CHECK(a.valid() && b.valid() && c.valid() && d.valid());
    const GravityOrigin oa = a.origin();
    const GravityOrigin ob = b.origin();
    const GravityOrigin oc = c.origin();
    const GravityOrigin od = d.origin();

    GRAVITY_TEST_CHECK(!oa.is_opaque);
    GRAVITY_TEST_CHECK(sv(oa.scheme) == "https");
    GRAVITY_TEST_CHECK(sv(oa.host) == "site.example");
    GRAVITY_TEST_CHECK(oa.port == GRAVITY_URL_HTTPS_PORT);
    GRAVITY_TEST_CHECK(gravity_origin_same(&oa, &ob));
    GRAVITY_TEST_CHECK(!gravity_origin_same(&oa, &oc));
    GRAVITY_TEST_CHECK(od.is_opaque);
    GRAVITY_TEST_CHECK(!gravity_origin_same(&od, &od));
    GRAVITY_TEST_CHECK(!d.is_special());
    GRAVITY_TEST_CHECK(d.pathname() == "blank");

    GRAVITY_TEST_CHECK(!gravity::Url::parse("").valid());
    GRAVITY_TEST_CHECK(!gravity::Url::parse("http://[::1").valid());
    GRAVITY_TEST_CHECK(!gravity::Url::parse("http://example.com:99999/").valid());
    return 0;
}

int test_url_idna_search_params_and_setters() {
    /* RFC 3492 Punycode domain round-trip & URL integration */
    const std::string uni_url = "https://m\xC3\xBCnchen.example/path?a=1&b=hello+world";
    auto u = gravity::Url::parse(uni_url);
    GRAVITY_TEST_CHECK(u.valid());
    GRAVITY_TEST_CHECK(u.hostname() == "xn--mnchen-3ya.example");

    GravityOwnedBuffer dec_buf{};
    GRAVITY_TEST_CHECK(gravity_url_domain_to_unicode(u.hostname().data(), u.hostname().size(),
                                                     nullptr, &dec_buf) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(dec_buf.data), dec_buf.length) ==
                       "m\xC3\xBCnchen.example");
    gravity_owned_buffer_free(&dec_buf);

    /* URL mutation setters */
    GRAVITY_TEST_CHECK(gravity_url_set_pathname(u.handle(), "/next/../v2", 11U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(u.pathname() == "/v2");
    GRAVITY_TEST_CHECK(gravity_url_set_search(u.handle(), "x=9&y=ok", 8U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(u.search() == "?x=9&y=ok");
    GRAVITY_TEST_CHECK(gravity_url_set_hash(u.handle(), "top", 3U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(u.hash() == "#top");

    /* Windows drive letter in file: scheme */
    auto win_file = gravity::Url::parse("file:///C|/Users/test.html");
    GRAVITY_TEST_CHECK(win_file.valid());
    GRAVITY_TEST_CHECK(win_file.pathname() == "/C:/Users/test.html");

    /* URLSearchParams */
    const std::string_view q_in = "?k=1&k=2&name=A+B";
    GravityUrlSearchParams* sp = gravity_url_search_params_create(q_in.data(), q_in.size(), nullptr);
    GRAVITY_TEST_CHECK(sp != nullptr && gravity_url_search_params_count(sp) == 3U);
    GravityStrSpan val{};
    GRAVITY_TEST_CHECK(gravity_url_search_params_get(sp, "name", 4U, &val));
    GRAVITY_TEST_CHECK(sv(val) == "A B");
    GRAVITY_TEST_CHECK(gravity_url_search_params_set(sp, "k", 1U, "99", 2U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_url_search_params_count(sp) == 2U);
    gravity_url_search_params_delete(sp, "name", 4U);
    GravityOwnedBuffer qstr{};
    GRAVITY_TEST_CHECK(gravity_url_search_params_to_string(sp, nullptr, &qstr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(qstr.data), qstr.length) == "k=99");
    gravity_owned_buffer_free(&qstr);
    gravity_url_search_params_destroy(sp);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_url_basic_and_default_ports);
    GRAVITY_RUN_TEST(test_url_ipv4_and_ipv6);
    GRAVITY_RUN_TEST(test_url_relative_resolution);
    GRAVITY_RUN_TEST(test_url_origins_and_errors);
    GRAVITY_RUN_TEST(test_url_idna_search_params_and_setters);
    GRAVITY_TEST_SUMMARY();
}
