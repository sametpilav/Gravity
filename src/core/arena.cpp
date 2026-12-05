#include "gravity/core/arena.h"
#include "gravity/core/spec_constants.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

namespace {

constexpr size_t kBlockGrowthFactor = 2U;
constexpr size_t kMinBlockAlignment = alignof(std::max_align_t);

struct ArenaBlock {
    ArenaBlock* next;
    size_t capacity;
    size_t used;
    uint8_t* data;
};

bool align_up(size_t value, size_t alignment, size_t* out) noexcept {
    if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
        return false;
    }
    size_t temp = 0U;
    if (!gravity_checked_add_size(value, alignment - 1U, &temp)) {
        return false;
    }
    *out = temp & ~(alignment - 1U);
    return true;
}

} /* namespace */

struct GravityArena {
    const GravityAllocator* allocator;
    size_t initial_block_bytes;
    size_t max_total_bytes;
    size_t next_block_bytes;
    size_t bytes_used;
    size_t bytes_reserved;
    size_t block_count;
    ArenaBlock* head;
    ArenaBlock* current;
};

namespace {

ArenaBlock* allocate_block(GravityArena* arena, size_t min_payload_bytes, size_t alignment) {
    const size_t align = alignment < kMinBlockAlignment ? kMinBlockAlignment : alignment;
    size_t target = arena->next_block_bytes;
    if (target < min_payload_bytes) {
        target = min_payload_bytes;
    }

    size_t header_padded = 0U;
    if (!align_up(sizeof(ArenaBlock), align, &header_padded)) {
        return nullptr;
    }

    size_t total_alloc = 0U;
    if (!gravity_checked_add_size(header_padded, target, &total_alloc)) {
        return nullptr;
    }

    size_t next_reserved = 0U;
    if (!gravity_checked_add_size(arena->bytes_reserved, total_alloc, &next_reserved) ||
        (arena->max_total_bytes > 0U && next_reserved > arena->max_total_bytes)) {
        return nullptr;
    }

    void* raw = gravity_alloc_aligned(arena->allocator, total_alloc, align);
    if (raw == nullptr) {
        return nullptr;
    }

    auto* block = static_cast<ArenaBlock*>(raw);
    block->next = nullptr;
    block->capacity = target;
    block->used = 0U;
    block->data = static_cast<uint8_t*>(raw) + header_padded;

    arena->bytes_reserved = next_reserved;
    arena->block_count += 1U;

    size_t grown = 0U;
    if (gravity_checked_mul_size(arena->next_block_bytes, kBlockGrowthFactor, &grown)) {
        arena->next_block_bytes = grown;
    }
    return block;
}

} /* namespace */

extern "C" {

GravityArenaConfig gravity_arena_default_config(void) {
    GravityArenaConfig cfg{};
    cfg.initial_block_bytes = static_cast<size_t>(GRAVITY_DEFAULT_ARENA_BLOCK_BYTES);
    cfg.max_total_bytes = static_cast<size_t>(GRAVITY_DEFAULT_MAX_ARENA_BYTES);
    cfg.allocator = gravity_default_allocator();
    return cfg;
}

GravityArena* gravity_arena_create(const GravityArenaConfig* config) {
    const GravityArenaConfig defaults = gravity_arena_default_config();
    const GravityArenaConfig effective = config != nullptr ? *config : defaults;
    const GravityAllocator* alloc =
        effective.allocator != nullptr ? effective.allocator : gravity_default_allocator();
    const size_t init_block =
        effective.initial_block_bytes > 0U ? effective.initial_block_bytes : defaults.initial_block_bytes;

    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityArena), alignof(GravityArena));
    if (mem == nullptr) {
        return nullptr;
    }
    auto* arena = new (mem) GravityArena{};
    arena->allocator = alloc;
    arena->initial_block_bytes = init_block;
    arena->max_total_bytes = effective.max_total_bytes;
    arena->next_block_bytes = init_block;
    arena->bytes_used = 0U;
    arena->bytes_reserved = sizeof(GravityArena);
    arena->block_count = 0U;
    arena->head = nullptr;
    arena->current = nullptr;
    return arena;
}

void gravity_arena_destroy(GravityArena* arena) {
    if (arena == nullptr) {
        return;
    }
    const GravityAllocator* alloc = arena->allocator;
    ArenaBlock* blk = arena->head;
    while (blk != nullptr) {
        ArenaBlock* next = blk->next;
        const size_t header_size = static_cast<size_t>(blk->data - reinterpret_cast<uint8_t*>(blk));
        const size_t total = header_size + blk->capacity;
        gravity_free_aligned(alloc, blk, total, kMinBlockAlignment);
        blk = next;
    }
    gravity_free_aligned(alloc, arena, sizeof(GravityArena), alignof(GravityArena));
}

void gravity_arena_reset(GravityArena* arena) {
    if (arena == nullptr) {
        return;
    }
    for (ArenaBlock* blk = arena->head; blk != nullptr; blk = blk->next) {
        blk->used = 0U;
    }
    arena->current = arena->head;
    arena->bytes_used = 0U;
}

void* gravity_arena_alloc(GravityArena* arena, size_t size, size_t alignment) {
    if (arena == nullptr) {
        return nullptr;
    }
    if (size == 0U) {
        size = 1U;
    }
    const size_t align = alignment == 0U ? kMinBlockAlignment : alignment;
    if ((align & (align - 1U)) != 0U) {
        return nullptr;
    }

    ArenaBlock* blk = arena->current;
    while (blk != nullptr) {
        const uintptr_t base_addr = reinterpret_cast<uintptr_t>(blk->data) + blk->used;
        size_t aligned_addr = 0U;
        if (align_up(static_cast<size_t>(base_addr), align, &aligned_addr)) {
            const size_t pad = aligned_addr - static_cast<size_t>(base_addr);
            size_t needed = 0U;
            if (gravity_checked_add_size(pad, size, &needed)) {
                size_t next_used = 0U;
                if (gravity_checked_add_size(blk->used, needed, &next_used) && next_used <= blk->capacity) {
                    void* ptr = blk->data + blk->used + pad;
                    blk->used = next_used;
                    arena->bytes_used += needed;
                    arena->current = blk;
                    return ptr;
                }
            }
        }
        blk = blk->next;
    }

    ArenaBlock* fresh = allocate_block(arena, size, align);
    if (fresh == nullptr) {
        return nullptr;
    }
    if (arena->head == nullptr) {
        arena->head = fresh;
    } else {
        ArenaBlock* tail = arena->current != nullptr ? arena->current : arena->head;
        while (tail->next != nullptr) {
            tail = tail->next;
        }
        tail->next = fresh;
    }
    arena->current = fresh;

    const uintptr_t base_addr = reinterpret_cast<uintptr_t>(fresh->data);
    size_t aligned_addr = 0U;
    if (!align_up(static_cast<size_t>(base_addr), align, &aligned_addr)) {
        return nullptr;
    }
    const size_t pad = aligned_addr - static_cast<size_t>(base_addr);
    size_t needed = 0U;
    if (!gravity_checked_add_size(pad, size, &needed) || needed > fresh->capacity) {
        return nullptr;
    }
    void* ptr = fresh->data + pad;
    fresh->used = needed;
    arena->bytes_used += needed;
    return ptr;
}

void* gravity_arena_calloc(GravityArena* arena, size_t count, size_t elem_size, size_t alignment) {
    size_t total = 0U;
    if (!gravity_checked_mul_size(count, elem_size, &total)) {
        return nullptr;
    }
    void* ptr = gravity_arena_alloc(arena, total, alignment);
    if (ptr != nullptr && total > 0U) {
        std::memset(ptr, 0, total);
    }
    return ptr;
}

char* gravity_arena_strdup_n(GravityArena* arena, const char* str, size_t len) {
    if (arena == nullptr || (str == nullptr && len > 0U)) {
        return nullptr;
    }
    size_t alloc_size = 0U;
    if (!gravity_checked_add_size(len, 1U, &alloc_size)) {
        return nullptr;
    }
    auto* out = static_cast<char*>(gravity_arena_alloc(arena, alloc_size, alignof(char)));
    if (out == nullptr) {
        return nullptr;
    }
    if (len > 0U) {
        std::memcpy(out, str, len);
    }
    out[len] = '\0';
    return out;
}

size_t gravity_arena_bytes_used(const GravityArena* arena) {
    return arena != nullptr ? arena->bytes_used : 0U;
}

size_t gravity_arena_bytes_reserved(const GravityArena* arena) {
    return arena != nullptr ? arena->bytes_reserved : 0U;
}

size_t gravity_arena_block_count(const GravityArena* arena) {
    return arena != nullptr ? arena->block_count : 0U;
}

} /* extern "C" */
