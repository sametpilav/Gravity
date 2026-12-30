#include "gravity/gravity.hpp"
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif
#include "test_harness.h"

#include <cstring>
#include <string_view>

namespace {

int test_w1d_url_svg_cssom_smoke() {
    constexpr std::string_view kHref = "https://example.org/path?a=1&b=2#frag";
    GravityUrl* url = nullptr;
    GRAVITY_TEST_CHECK(gravity_url_parse(kHref.data(), kHref.size(), nullptr, nullptr, &url) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(url != nullptr);
    const GravityStrSpan parsed = gravity_url_href(url);
    GRAVITY_TEST_CHECK(parsed.length == kHref.size());
    GRAVITY_TEST_CHECK(std::memcmp(parsed.data, kHref.data(), kHref.size()) == 0);
    gravity_url_destroy(url);

    constexpr std::string_view kQuery = "k=1&k=2";
    GravityUrlSearchParams* sp = gravity_url_search_params_create(kQuery.data(), kQuery.size(), nullptr);
    GRAVITY_TEST_CHECK(sp != nullptr && gravity_url_search_params_count(sp) == 2U);
    gravity_url_search_params_destroy(sp);

#ifdef GRAVITY_HAVE_QUICKJS
    const GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    GRAVITY_TEST_CHECK(qcfg.memory_limit_bytes == GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES);
#endif
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1d_url_svg_cssom_smoke);
    GRAVITY_TEST_SUMMARY();
}
