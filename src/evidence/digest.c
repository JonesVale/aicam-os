/* evidence/digest.c —— 逐层张量摘要链（B-04） */
#include "evidence/digest.h"

#include <string.h>

/* FNV-1a 64 的规范常量：偏移基值 14695981039346656037、质数 1099511628211。
 * 这一条必须与规范一致——我们要向第三方证明"这个指纹你可以自己重算"，
 * 自造一个基值就等于要求对方采用我们的实现，那就不叫可复算了。 */
#define FNV_OFFSET 14695981039346656037ull
#define FNV_PRIME  1099511628211ull

/* 显式小端写入：不依赖主机字节序，也不依赖 memcpy 之后的位模式解释 */
static uint64_t fnv_u64(uint64_t h, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) {
        h = (h ^ (uint64_t)((v >> (8 * i)) & 0xFFu)) * FNV_PRIME;
    }
    return h;
}

static uint64_t fnv_str(uint64_t h, const char *s)
{
    while (*s != '\0') {
        h = (h ^ (uint64_t)(uint8_t)*s) * FNV_PRIME;
        s++;
    }
    return h;
}

uint64_t aicam_digest_bytes(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint64_t       h = FNV_OFFSET;
    size_t         i;

    if (b == NULL) {
        return 0u;
    }
    for (i = 0; i < n; i++) {
        h = (h ^ (uint64_t)b[i]) * FNV_PRIME;
    }
    return h;
}

aicam_status aicam_digest_init(aicam_arena *a, int cap, aicam_digest *d)
{
    if (a == NULL || d == NULL || cap <= 0 || cap > 4096) {
        return AICAM_ERR_ARG;
    }
    d->recs = (aicam_digest_rec *)aicam_arena_alloc(a,
                                                    (size_t)cap * sizeof(aicam_digest_rec), 64u);
    if (d->recs == NULL) {
        return AICAM_ERR_NOMEM;
    }
    d->count = 0;
    d->cap = cap;
    d->chain = FNV_OFFSET;
    return AICAM_OK;
}

aicam_status aicam_digest_add(aicam_digest *d, const char *name, const aicam_tensor *t)
{
    uint64_t          h;
    aicam_digest_rec *r;
    int               i;

    if (d == NULL || name == NULL || t == NULL || d->recs == NULL) {
        return AICAM_ERR_ARG;
    }
    if (t->data == NULL || t->count == 0u) {
        return AICAM_ERR_ARG;
    }
    if (d->count >= d->cap) {
        return AICAM_ERR_STATE;   /* 摘要链不允许丢层 */
    }

    r = &d->recs[d->count];
    (void)memset(r, 0, sizeof *r);
    (void)strncpy(r->name, name, AICAM_DIGEST_NAME - 1);
    r->ndim = t->ndim;
    for (i = 0; i < 4; i++) {
        r->dim[i] = t->dim[i];
    }
    r->tensor_hash = aicam_tensor_checksum(t);

    h = d->chain;
    h = fnv_str(h, r->name);
    h = fnv_u64(h, (uint64_t)(unsigned)r->ndim);
    for (i = 0; i < 4; i++) {
        h = fnv_u64(h, (uint64_t)(unsigned)r->dim[i]);
    }
    h = fnv_u64(h, r->tensor_hash);

    r->chain = h;
    d->chain = h;
    d->count++;
    return AICAM_OK;
}

uint64_t aicam_digest_chain(const aicam_digest *d)
{
    return (d != NULL) ? d->chain : 0u;
}

const aicam_digest_rec *aicam_digest_at(const aicam_digest *d, int i)
{
    if (d == NULL || d->recs == NULL || i < 0 || i >= d->count) {
        return NULL;
    }
    return &d->recs[i];
}

int aicam_digest_first_diff(const aicam_digest *x, const aicam_digest *y,
                            char *out_name, size_t out_cap)
{
    int limit;
    int i;

    if (out_name != NULL && out_cap > 0u) {
        out_name[0] = '\0';
    }
    if (x == NULL || y == NULL || x->recs == NULL || y->recs == NULL) {
        return 0;
    }

    limit = (x->count < y->count) ? x->count : y->count;
    for (i = 0; i < limit; i++) {
        const aicam_digest_rec *a = &x->recs[i];
        const aicam_digest_rec *b = &y->recs[i];
        int same = (a->tensor_hash == b->tensor_hash)
                   && (a->ndim == b->ndim)
                   && (strncmp(a->name, b->name, AICAM_DIGEST_NAME) == 0);
        if (!same) {
            if (out_name != NULL && out_cap > 0u) {
                (void)strncpy(out_name, a->name, out_cap - 1u);
                out_name[out_cap - 1u] = '\0';
            }
            return i;
        }
    }
    if (x->count != y->count) {
        if (out_name != NULL && out_cap > 0u) {
            const aicam_digest_rec *r = (limit < x->count) ? &x->recs[limit] : &y->recs[limit];
            (void)strncpy(out_name, r->name, out_cap - 1u);
            out_name[out_cap - 1u] = '\0';
        }
        return limit;
    }
    if (x->chain != y->chain) {
        /* 逐层都相同但链不同，说明记录外的状态被改了，属于内部不一致 */
        return limit;
    }
    return -1;
}
