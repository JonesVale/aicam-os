/* kernel/weights.c —— 权重容器解析（A-08） */
#include "kernel/weights.h"

#include <string.h>

static uint32_t rd_u32(const uint8_t *p)
{
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    uint64_t lo = (uint64_t)rd_u32(p);
    uint64_t hi = (uint64_t)rd_u32(p + 4);
    return lo | (hi << 32);
}

aicam_status aicam_weights_load(aicam_arena *a, const uint8_t *buf, size_t len, aicam_weights *w)
{
    uint32_t      magic;
    uint32_t      version;
    uint32_t      count;
    size_t        head;
    size_t        entry_bytes;
    size_t        payload_start;
    size_t        i;
    aicam_w_entry *entries;

    if (a == NULL || buf == NULL || w == NULL) {
        return AICAM_ERR_ARG;
    }
    if (len < 16u) {
        return AICAM_ERR_FORMAT;
    }
    magic = rd_u32(buf);
    version = rd_u32(buf + 4);
    count = rd_u32(buf + 8);
    if (magic != AICAM_W_MAGIC) {
        return AICAM_ERR_FORMAT;
    }
    if (version != AICAM_W_VERSION) {
        return AICAM_ERR_UNSUPPORTED;
    }
    if (count == 0u || count > (uint32_t)AICAM_W_MAX) {
        return AICAM_ERR_FORMAT;
    }

    entry_bytes = 32u + 4u + 4u + 16u + 8u + 8u;
    head = 16u + (size_t)count * entry_bytes;
    if (head > len) {
        return AICAM_ERR_FORMAT;
    }
    payload_start = (head + 63u) & ~(size_t)63u;
    if (payload_start > len) {
        return AICAM_ERR_FORMAT;
    }

    entries = (aicam_w_entry *)aicam_arena_alloc(a, (size_t)count * sizeof(aicam_w_entry), 64u);
    if (entries == NULL) {
        return AICAM_ERR_NOMEM;
    }

    for (i = 0; i < (size_t)count; i++) {
        const uint8_t *p = buf + 16u + i * entry_bytes;
        aicam_w_entry *e = &entries[i];
        size_t         need = 1u;
        int            d;

        (void)memcpy(e->name, p, AICAM_W_NAME);
        e->name[AICAM_W_NAME - 1] = '\0';   /* 名字必须收尾，哪怕文件里没写 */
        e->dt = (aicam_dtype)rd_u32(p + 32u);
        e->ndim = (int)rd_u32(p + 36u);
        if (e->dt != AICAM_DT_F32 && e->dt != AICAM_DT_F16) {
            return AICAM_ERR_FORMAT;
        }
        if (e->ndim < 1 || e->ndim > 4) {
            return AICAM_ERR_FORMAT;
        }
        for (d = 0; d < 4; d++) {
            e->dim[d] = (int)rd_u32(p + 40u + (size_t)d * 4u);
            if (d < e->ndim) {
                if (e->dim[d] <= 0) {
                    return AICAM_ERR_FORMAT;
                }
                need *= (size_t)e->dim[d];
            }
        }
        e->offset = (size_t)rd_u64(p + 56u);
        e->bytes = (size_t)rd_u64(p + 64u);

        if (e->bytes != need * (e->dt == AICAM_DT_F16 ? 2u : 4u)) {
            return AICAM_ERR_FORMAT;   /* 形状与字节数必须自洽，不容忍"多个尾巴" */
        }
        if (e->offset > len - payload_start || e->bytes > len - payload_start - e->offset) {
            return AICAM_ERR_FORMAT;
        }
    }

    w->payload = buf + payload_start;
    w->payload_bytes = len - payload_start;
    w->count = (int)count;
    w->entries = entries;
    return AICAM_OK;
}

int aicam_weights_count(const aicam_weights *w)
{
    return (w != NULL) ? w->count : 0;
}

const char *aicam_weights_name(const aicam_weights *w, int i)
{
    if (w == NULL || w->entries == NULL || i < 0 || i >= w->count) {
        return NULL;
    }
    return w->entries[i].name;
}

aicam_status aicam_weights_bind(const aicam_weights *w, const char *name,
                                aicam_dtype dt, int ndim, const int *dim,
                                aicam_tensor *out)
{
    int i;
    int d;

    if (w == NULL || name == NULL || out == NULL || dim == NULL) {
        return AICAM_ERR_ARG;
    }
    if (w->payload == NULL) {
        return AICAM_ERR_STATE;
    }

    for (i = 0; i < w->count; i++) {
        const aicam_w_entry *e = &w->entries[i];
        if (strncmp(e->name, name, AICAM_W_NAME) != 0) {
            continue;
        }
        if (e->dt != dt || e->ndim != ndim) {
            return AICAM_ERR_FORMAT;
        }
        for (d = 0; d < ndim; d++) {
            if (e->dim[d] != dim[d]) {
                return AICAM_ERR_FORMAT;
            }
        }
        out->dt = e->dt;
        out->ndim = e->ndim;
        out->count = 1u;
        for (d = 0; d < 4; d++) {
            out->dim[d] = (d < ndim) ? e->dim[d] : 0;
            if (d < ndim) {
                out->count *= (size_t)e->dim[d];
            }
        }
        /* 只给视图，不复制：权重只读，复制既多占一份内存也掩盖了错误绑定 */
        out->data = (void *)(w->payload + e->offset);
        return AICAM_OK;
    }
    return AICAM_ERR_STATE; /* 名字不在容器里 */
}
