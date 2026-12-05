#ifndef GRAVITY_CORE_ALLOCATOR_H
#define GRAVITY_CORE_ALLOCATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Dependency-inverted allocator interface.
 * Passing nullptr to any API selects the safe C runtime allocator fallback.
 */
typedef void* (*GravityAllocFn)(size_t size, size_t alignment, void* user_ctx);
typedef void* (*GravityReallocFn)(void* ptr, size_t old_size, size_t new_size, size_t alignment, void* user_ctx);
typedef void (*GravityFreeFn)(void* ptr, size_t size, size_t alignment, void* user_ctx);

typedef struct GravityAllocator {
    GravityAllocFn alloc;
    GravityReallocFn realloc;
    GravityFreeFn free;
    void* user_ctx;
} GravityAllocator;

const GravityAllocator* gravity_default_allocator(void);

void* gravity_alloc_aligned(const GravityAllocator* alloc, size_t size, size_t alignment);
void* gravity_realloc_aligned(const GravityAllocator* alloc,
                              void* ptr,
                              size_t old_size,
                              size_t new_size,
                              size_t alignment);
void gravity_free_aligned(const GravityAllocator* alloc, void* ptr, size_t size, size_t alignment);

bool gravity_checked_add_size(size_t a, size_t b, size_t* out);
bool gravity_checked_mul_size(size_t a, size_t b, size_t* out);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_ALLOCATOR_H */
