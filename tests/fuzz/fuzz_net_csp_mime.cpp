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
        (void)gravity_csp_allows_inline(csp, GRAVITY_CSP_STYLE_SRC, raw, split);
        gravity_csp_destroy(csp);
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
