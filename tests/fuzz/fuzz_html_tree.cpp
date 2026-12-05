#include "gravity/gravity.h"

#include <cstddef>
#include <cstdint>

namespace {

constexpr size_t kMaxFuzzHtmlBytes = 65536U;

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (data == nullptr || size > kMaxFuzzHtmlBytes) {
        return 0;
    }

    GravityHtmlParseOptions popts = gravity_html_default_options();
    GravityDocument* doc = nullptr;
    if (gravity_html_parse_utf8(reinterpret_cast<const char*>(data), size, &popts, &doc) == GRAVITY_OK &&
        doc != nullptr) {
        GravityOwnedBuffer serialized{};
        if (gravity_html_serialize(doc, gravity_document_root(doc), nullptr, &serialized) == GRAVITY_OK) {
            gravity_owned_buffer_free(&serialized);
        }
        gravity_document_destroy(doc);
    }
    return 0;
}
