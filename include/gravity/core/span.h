#ifndef GRAVITY_CORE_SPAN_H
#define GRAVITY_CORE_SPAN_H

#include "gravity/core/allocator.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GravityByteSpan {
    const uint8_t* data;
    size_t length;
} GravityByteSpan;

typedef struct GravityStrSpan {
    const char* data;
    size_t length;
} GravityStrSpan;

typedef struct GravityOwnedBuffer {
    uint8_t* data;
    size_t length;
    size_t capacity;
    const GravityAllocator* allocator;
} GravityOwnedBuffer;

GravityStrSpan gravity_str_from_cstr(const char* cstr);
bool gravity_str_eq(GravityStrSpan a, GravityStrSpan b);
bool gravity_str_eq_ascii_ci(GravityStrSpan a, GravityStrSpan b);

void gravity_owned_buffer_free(GravityOwnedBuffer* buf);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_SPAN_H */
