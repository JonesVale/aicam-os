#include "host/arena.h"

#define AICAM_ARENA_ALIGN ((size_t)AICAM_ALIGN64)

static size_t g_high_water = 0;

aicam_status aicam_arena_init(aicam_arena *a, void *mem, size_t bytes)
{
    uintptr_t raw;
    uintptr_t aligned;
    size_t    loss;

    if (a == NULL || mem == NULL) {
        return AICAM_ERR_ARG;
    }
    raw = (uintptr_t)mem;
    aligned = (raw + (uintptr_t)(AICAM_ARENA_ALIGN - 1u)) & ~(uintptr_t)(AICAM_ARENA_ALIGN - 1u);
    loss = (size_t)(aligned - raw);
    if (bytes <= loss + AICAM_ARENA_ALIGN) {
        return AICAM_ERR_ARG;
    }
    a->base = (uint8_t *)aligned;
    a->size = bytes - loss;
    a->used = 0;
    return AICAM_OK;
}

aicam_status aicam_arena_sub(aicam_arena *parent, size_t bytes, aicam_arena *child)
{
    void *p;

    if (parent == NULL || child == NULL) {
        return AICAM_ERR_ARG;
    }
    p = aicam_arena_alloc(parent, bytes, AICAM_ARENA_ALIGN);
    if (p == NULL) {
        return AICAM_ERR_NOMEM;
    }
    /* 子区已按 64 字节对齐，init 只会做一次空转对齐，不会再扣损耗 */
    return aicam_arena_init(child, p, bytes);
}

void *aicam_arena_alloc(aicam_arena *a, size_t bytes, size_t align)
{
    uintptr_t cur;
    uintptr_t aligned;
    size_t    pad;

    if (a == NULL || bytes == 0u) {
        return NULL;
    }
    if (align == 0u || (align & (align - 1u)) != 0u) {
        return NULL; /* 只接受 2 的幂 */
    }
    if (align > AICAM_ARENA_ALIGN && align > a->size) {
        return NULL; /* 对齐要求超过整块容量，必然失败，提前短路避免溢出 */
    }

    cur = (uintptr_t)(a->base + a->used);
    aligned = (cur + (uintptr_t)(align - 1u)) & ~(uintptr_t)(align - 1u);
    pad = (size_t)(aligned - cur);

    /* 先减后比，避免 pad + bytes 溢出后误判为充足 */
    if (pad > a->size - a->used) {
        return NULL;
    }
    if (bytes > a->size - a->used - pad) {
        return NULL;
    }

    a->used += pad + bytes;
    if (a->used > g_high_water) {
        g_high_water = a->used;
    }
    return (void *)aligned;
}

size_t aicam_arena_used(const aicam_arena *a)
{
    return a == NULL ? 0u : a->used;
}

size_t aicam_arena_left(const aicam_arena *a)
{
    if (a == NULL || a->used > a->size) {
        return 0u;
    }
    return a->size - a->used;
}

void aicam_arena_reset(aicam_arena *a)
{
    if (a != NULL) {
        a->used = 0;
        g_high_water = 0;
    }
}

size_t aicam_arena_high_water(const aicam_arena *a)
{
    (void)a;
    return g_high_water;
}
