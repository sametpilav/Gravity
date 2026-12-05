#include "gravity/core/span.h"

#include <cstring>

namespace {

constexpr unsigned char kAsciiUpperA = 'A';
constexpr unsigned char kAsciiUpperZ = 'Z';
constexpr unsigned char kAsciiCaseDelta = 'a' - 'A';

unsigned char to_ascii_lower(unsigned char ch) noexcept {
    if (ch >= kAsciiUpperA && ch <= kAsciiUpperZ) {
        return static_cast<unsigned char>(ch + kAsciiCaseDelta);
    }
    return ch;
}

} /* namespace */

extern "C" {

GravityStrSpan gravity_str_from_cstr(const char* cstr) {
    GravityStrSpan span{nullptr, 0U};
    if (cstr != nullptr) {
        span.data = cstr;
        span.length = std::strlen(cstr);
    }
    return span;
}

bool gravity_str_eq(GravityStrSpan a, GravityStrSpan b) {
    if (a.length != b.length) {
        return false;
    }
    if (a.length == 0U) {
        return true;
    }
    return std::memcmp(a.data, b.data, a.length) == 0;
}

bool gravity_str_eq_ascii_ci(GravityStrSpan a, GravityStrSpan b) {
    if (a.length != b.length) {
        return false;
    }
    for (size_t i = 0U; i < a.length; ++i) {
        if (to_ascii_lower(static_cast<unsigned char>(a.data[i])) !=
            to_ascii_lower(static_cast<unsigned char>(b.data[i]))) {
            return false;
        }
    }
    return true;
}

void gravity_owned_buffer_free(GravityOwnedBuffer* buf) {
    if (buf == nullptr) {
        return;
    }
    if (buf->data != nullptr) {
        gravity_free_aligned(buf->allocator, buf->data, buf->capacity, alignof(uint8_t));
    }
    buf->data = nullptr;
    buf->length = 0U;
    buf->capacity = 0U;
}

} /* extern "C" */
