#ifndef GRAVITY_CORE_ARENA_H
#define GRAVITY_CORE_ARENA_H

#include "gravity/core/allocator.h"
#include "gravity/core/status.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GravityArena GravityArena;

typedef struct GravityArenaConfig {
    size_t initial_block_bytes;
    size_t max_total_bytes;
    const GravityAllocator* allocator;
} GravityArenaConfig;

GravityArenaConfig gravity_arena_default_config(void);
GravityArena* gravity_arena_create(const GravityArenaConfig* config);
void gravity_arena_destroy(GravityArena* arena);
void gravity_arena_reset(GravityArena* arena);

void* gravity_arena_alloc(GravityArena* arena, size_t size, size_t alignment);
void* gravity_arena_calloc(GravityArena* arena, size_t count, size_t elem_size, size_t alignment);
char* gravity_arena_strdup_n(GravityArena* arena, const char* str, size_t len);

size_t gravity_arena_bytes_used(const GravityArena* arena);
size_t gravity_arena_bytes_reserved(const GravityArena* arena);
size_t gravity_arena_block_count(const GravityArena* arena);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_ARENA_H */
