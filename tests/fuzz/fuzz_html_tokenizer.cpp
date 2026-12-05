#include "gravity/gravity.h"

#include <cstddef>
#include <cstdint>

namespace {

constexpr size_t kMaxFuzzInputBytes = 65536U;

void on_fuzz_token(const GravityHtmlToken* token, void* ctx) {
    (void)token;
    (void)ctx;
}

void on_fuzz_error(GravityHtmlParseErrorCode code,
                   size_t line,
                   size_t column,
                   void* ctx) {
    (void)code;
    (void)line;
    (void)column;
    (void)ctx;
}

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (data == nullptr || size > kMaxFuzzInputBytes) {
        return 0;
    }

    GravityHtmlTokenizerConfig cfg{};
    cfg.limits = gravity_html_default_limits();
    cfg.on_token = on_fuzz_token;
    cfg.on_error = on_fuzz_error;

    GravityHtmlTokenizer* tok = gravity_html_tokenizer_create(&cfg);
    if (tok == nullptr) {
        return 0;
    }

    /* Feed in split chunks to stress UTF-8 boundary and lookahead re-entry */
    const size_t half = size / 2U;
    if (half > 0U) {
        (void)gravity_html_tokenizer_feed_utf8(tok, data, half, false);
    }
    (void)gravity_html_tokenizer_feed_utf8(tok, data + half, size - half, true);
    gravity_html_tokenizer_destroy(tok);
    return 0;
}
