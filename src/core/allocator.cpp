#include "gravity/core/allocator.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

constexpr size_t kMinAlignment = alignof(std::max_align_t);

bool is_power_of_two(size_t value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

size_t normalize_alignment(size_t alignment) noexcept {
    if (alignment <= kMinAlignment) {
        return kMinAlignment;
    }
    if (!is_power_of_two(alignment)) {
        return 0U;
    }
    return alignment;
}

void* default_alloc(size_t size, size_t alignment, void* /*user_ctx*/) {
    if (size == 0U) {
        size = 1U;
    }
    const size_t norm = normalize_alignment(alignment);
    if (norm == 0U) {
        return nullptr;
    }
    if (norm <= kMinAlignment) {
        return std::malloc(size);
    }
#if defined(_WIN32)
    return _aligned_malloc(size, norm);
#else
    /* std::aligned_alloc requires size to be a multiple of alignment */
    size_t padded = 0U;
    if (!gravity_checked_add_size(size, norm - 1U, &padded)) {
        return nullptr;
    }
    padded = (padded / norm) * norm;
    return std::aligned_alloc(norm, padded);
#endif
}

void default_free(void* ptr, size_t /*size*/, size_t alignment, void* /*user_ctx*/) {
    if (ptr == nullptr) {
        return;
    }
    const size_t norm = normalize_alignment(alignment);
    if (norm <= kMinAlignment) {
        std::free(ptr);
        return;
    }
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

void* default_realloc(void* ptr,
                      size_t old_size,
                      size_t new_size,
                      size_t alignment,
                      void* user_ctx) {
    const size_t norm = normalize_alignment(alignment);
    if (norm == 0U) {
        return nullptr;
    }
    if (new_size == 0U) {
        default_free(ptr, old_size, norm, user_ctx);
        return nullptr;
    }
    if (norm <= kMinAlignment) {
        return std::realloc(ptr, new_size);
    }
    void* fresh = default_alloc(new_size, norm, user_ctx);
    if (fresh == nullptr) {
        return nullptr;
    }
    if (ptr != nullptr && old_size > 0U) {
        const size_t copy_bytes = old_size < new_size ? old_size : new_size;
        std::memcpy(fresh, ptr, copy_bytes);
        default_free(ptr, old_size, norm, user_ctx);
    }
    return fresh;
}

const GravityAllocator kDefaultAllocator = {
    &default_alloc,
    &default_realloc,
    &default_free,
    nullptr,
};

const GravityAllocator* resolve_allocator(const GravityAllocator* alloc) noexcept {
    if (alloc == nullptr || alloc->alloc == nullptr || alloc->free == nullptr) {
        return &kDefaultAllocator;
    }
    return alloc;
}

} /* namespace */

extern "C" {

const GravityAllocator* gravity_default_allocator(void) {
    return &kDefaultAllocator;
}

void* gravity_alloc_aligned(const GravityAllocator* alloc, size_t size, size_t alignment) {
    const GravityAllocator* resolved = resolve_allocator(alloc);
    return resolved->alloc(size, alignment, resolved->user_ctx);
}

void* gravity_realloc_aligned(const GravityAllocator* alloc,
                              void* ptr,
                              size_t old_size,
                              size_t new_size,
                              size_t alignment) {
    const GravityAllocator* resolved = resolve_allocator(alloc);
    if (resolved->realloc != nullptr) {
        return resolved->realloc(ptr, old_size, new_size, alignment, resolved->user_ctx);
    }
    if (new_size == 0U) {
        resolved->free(ptr, old_size, alignment, resolved->user_ctx);
        return nullptr;
    }
    void* fresh = resolved->alloc(new_size, alignment, resolved->user_ctx);
    if (fresh == nullptr) {
        return nullptr;
    }
    if (ptr != nullptr && old_size > 0U) {
        const size_t copy_bytes = old_size < new_size ? old_size : new_size;
        std::memcpy(fresh, ptr, copy_bytes);
        resolved->free(ptr, old_size, alignment, resolved->user_ctx);
    }
    return fresh;
}

void gravity_free_aligned(const GravityAllocator* alloc, void* ptr, size_t size, size_t alignment) {
    if (ptr == nullptr) {
        return;
    }
    const GravityAllocator* resolved = resolve_allocator(alloc);
    resolved->free(ptr, size, alignment, resolved->user_ctx);
}

bool gravity_checked_add_size(size_t a, size_t b, size_t* out) {
    if (out == nullptr) {
        return false;
    }
    if (a > (std::numeric_limits<size_t>::max)() - b) {
        return false;
    }
    *out = a + b;
    return true;
}

bool gravity_checked_mul_size(size_t a, size_t b, size_t* out) {
    if (out == nullptr) {
        return false;
    }
    if (a != 0U && b > (std::numeric_limits<size_t>::max)() / a) {
        return false;
    }
    *out = a * b;
    return true;
}

} /* extern "C" */
