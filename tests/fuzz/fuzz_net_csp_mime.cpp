#include "gravity/gravity.h"

#include <cstddef>
#include <cstdint>

namespace {

constexpr size_t kMaxFuzzNetBytes = 65536U;

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (data == nullptr || size > kMaxFuzzNetBytes) {
        return 0;
    }

    const char* raw = reinterpret_cast<const char*>(data);
    const size_t split = size / 2U;

    (void)gravity_net_sniff_mime(raw, split, (size & 1U) != 0U, data + split, size - split);
    (void)gravity_net_is_forbidden_header_name(raw, size);
    (void)gravity_net_is_forbidden_method(raw, size);

    GravityUrl* self_url = nullptr;
    (void)gravity_url_parse("https://self.example/app", 24U, nullptr, nullptr, &self_url);

    GravityCspPolicy* csp = nullptr;
    if (gravity_csp_parse(raw, size, self_url, nullptr, &csp) == GRAVITY_OK && csp != nullptr) {
        (void)gravity_csp_allows_url(csp, GRAVITY_CSP_SCRIPT_SRC, self_url);
        (void)gravity_csp_allows_inline_ex(csp, GRAVITY_CSP_STYLE_SRC, raw, split, raw + split,
                                           size - split);
        (void)gravity_csp_allows_eval(csp);
        (void)gravity_csp_has_upgrade_insecure_requests(csp);
        gravity_csp_destroy(csp);
    }

    (void)gravity_net_verify_integrity(raw, split, data + split, size - split);
    (void)gravity_net_referrer_policy_from_header(raw, size);

    GravityHstsStore* hsts = gravity_net_hsts_create(nullptr);
    if (hsts != nullptr) {
        (void)gravity_net_hsts_process_header(hsts, self_url, raw, size);
        gravity_net_hsts_destroy(hsts);
    }

    GravitySseParser* sse = gravity_sse_parser_create(nullptr, nullptr, nullptr);
    if (sse != nullptr) {
        (void)gravity_sse_parser_feed(sse, data, size);
        (void)gravity_sse_parser_finish(sse);
        gravity_sse_parser_destroy(sse);
    }

    GravityCookieJar* jar = gravity_net_cookie_jar_create(nullptr);
    if (jar != nullptr) {
        (void)gravity_net_cookie_jar_set_from_header(jar, self_url, raw, size, true);
        GravityOwnedBuffer hdr{};
        if (gravity_net_cookie_jar_format_header(jar, self_url, nullptr, &hdr) == GRAVITY_OK) {
            gravity_owned_buffer_free(&hdr);
        }
        gravity_net_cookie_jar_destroy(jar);
    }

    gravity_url_destroy(self_url);
    return 0;
}
