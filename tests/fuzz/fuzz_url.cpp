#include "gravity/gravity.h"

#include <cstddef>
#include <cstdint>

namespace {

constexpr size_t kMaxFuzzUrlBytes = 16384U;

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (data == nullptr || size > kMaxFuzzUrlBytes) {
        return 0;
    }

    const char* raw = reinterpret_cast<const char*>(data);
    GravityUrl* base = nullptr;
    (void)gravity_url_parse("https://fuzz.example/base/dir/page.html?k=v#h", 44U, nullptr, nullptr, &base);

    GravityUrl* parsed = nullptr;
    if (gravity_url_parse(raw, size, base, nullptr, &parsed) == GRAVITY_OK && parsed != nullptr) {
        const GravityStrSpan search_sp = gravity_url_search(parsed);
        GravityUrlSearchParams* sp =
            gravity_url_search_params_create(search_sp.data, search_sp.length, nullptr);
        if (sp != nullptr) {
            GravityOwnedBuffer serialized{};
            if (gravity_url_search_params_to_string(sp, nullptr, &serialized) == GRAVITY_OK) {
                gravity_owned_buffer_free(&serialized);
            }
            gravity_url_search_params_destroy(sp);
        }
        (void)gravity_url_set_pathname(parsed, raw, size);
        (void)gravity_url_set_search(parsed, raw, size);
        (void)gravity_url_set_hash(parsed, raw, size);
        (void)gravity_url_origin(parsed);
        gravity_url_destroy(parsed);
    }

    GravityOwnedBuffer ascii_buf{};
    if (gravity_url_domain_to_ascii(raw, size, nullptr, &ascii_buf) == GRAVITY_OK) {
        GravityOwnedBuffer utf8_buf{};
        if (gravity_url_domain_to_unicode(reinterpret_cast<const char*>(ascii_buf.data),
                                          ascii_buf.length, nullptr, &utf8_buf) == GRAVITY_OK) {
            gravity_owned_buffer_free(&utf8_buf);
        }
        gravity_owned_buffer_free(&ascii_buf);
    }

    gravity_url_destroy(base);
    return 0;
}
