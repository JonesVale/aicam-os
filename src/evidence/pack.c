/* evidence/pack.c —— 证据包（B-06） */
#include "evidence/pack.h"

#include <string.h>

#include "evidence/sha256.h"

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) {
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    }
}

aicam_status aicam_pack_init(aicam_pack *p, uint8_t *buf, size_t cap)
{
    if (p == NULL || buf == NULL || cap < AICAM_PACK_HDR) {
        return AICAM_ERR_ARG;
    }
    (void)memset(buf, 0, cap);
    p->buf = buf;
    p->cap = cap;
    p->len = AICAM_PACK_HDR;
    p->count = 0;
    p->finished = 0;
    return AICAM_OK;
}

aicam_status aicam_pack_add(aicam_pack *p, const char *name, const uint8_t *data, size_t n)
{
    size_t   need;
    uint8_t *e;
    int      i;

    if (p == NULL || p->buf == NULL || name == NULL || (data == NULL && n > 0u)) {
        return AICAM_ERR_ARG;
    }
    if (p->finished) {
        return AICAM_ERR_STATE;
    }
    if (strlen(name) >= AICAM_PACK_NAME) {
        return AICAM_ERR_ARG;   /* 名字不截断：截断会让两条记录看起来一样 */
    }
    /* 重名会让"改哪一条"含糊，直接拒绝 */
    for (i = AICAM_PACK_HDR; i < (int)p->len; ) {
        const uint8_t *q = p->buf + i;
        uint64_t       len = (uint64_t)q[32] | ((uint64_t)q[33] << 8) | ((uint64_t)q[34] << 16)
                           | ((uint64_t)q[35] << 24) | ((uint64_t)q[36] << 32)
                           | ((uint64_t)q[37] << 40) | ((uint64_t)q[38] << 48)
                           | ((uint64_t)q[39] << 56);
        if (strncmp((const char *)q, name, AICAM_PACK_NAME) == 0) {
            return AICAM_ERR_ARG;
        }
        i += (int)(40u + (size_t)len + 32u);
    }

    need = 40u + 32u + n;   /* name + len + sha256 + data */
    if (p->len + need > p->cap) {
        return AICAM_ERR_NOMEM;
    }

    e = p->buf + p->len;
    (void)memset(e, 0, 40u);
    (void)memcpy(e, name, strlen(name));
    put_u64(e + 32u, (uint64_t)n);
    aicam_sha256(data, n, e + 40u);
    if (n > 0u) {
        (void)memcpy(e + 72u, data, n);
    }
    p->len += need;
    p->count++;
    return AICAM_OK;
}

aicam_status aicam_pack_finish(aicam_pack *p, uint8_t manifest[32])
{
    if (p == NULL || p->buf == NULL || manifest == NULL) {
        return AICAM_ERR_ARG;
    }
    if (p->finished) {
        return AICAM_ERR_STATE;
    }
    /* manifest 覆盖全部条目：名字、长度、条目摘要与数据都在里面 */
    aicam_sha256(p->buf + AICAM_PACK_HDR, p->len - AICAM_PACK_HDR, manifest);
    (void)memcpy(p->buf, "AICEVPK", 8u);
    put_u32(p->buf + 8u, 1u);
    put_u32(p->buf + 12u, (uint32_t)p->count);
    (void)memcpy(p->buf + 16u, manifest, 32u);
    p->finished = 1;
    return AICAM_OK;
}

const uint8_t *aicam_pack_data(const aicam_pack *p)
{
    return (p != NULL) ? p->buf : NULL;
}

size_t aicam_pack_size(const aicam_pack *p)
{
    return (p != NULL) ? p->len : 0u;
}

int aicam_pack_count(const aicam_pack *p)
{
    return (p != NULL) ? p->count : 0;
}

aicam_status aicam_pack_get(const uint8_t *buf, size_t len, const char *name,
                            const uint8_t **data, size_t *n)
{
    size_t off;

    if (buf == NULL || name == NULL || data == NULL || n == NULL) {
        return AICAM_ERR_ARG;
    }
    if (len < AICAM_PACK_HDR || memcmp(buf, "AICEVPK", 8u) != 0) {
        return AICAM_ERR_FORMAT;
    }
    off = AICAM_PACK_HDR;
    while (off + 72u <= len) {
        uint64_t elen = (uint64_t)buf[off + 32u] | ((uint64_t)buf[off + 33u] << 8)
                      | ((uint64_t)buf[off + 34u] << 16) | ((uint64_t)buf[off + 35u] << 24)
                      | ((uint64_t)buf[off + 36u] << 32) | ((uint64_t)buf[off + 37u] << 40)
                      | ((uint64_t)buf[off + 38u] << 48) | ((uint64_t)buf[off + 39u] << 56);
        size_t need = 72u + (size_t)elen;

        if ((uint64_t)(len - off - 72u) < elen || need < 72u || off + need > len) {
            return AICAM_ERR_FORMAT;   /* 长度字段越界，不按它继续走 */
        }
        if (strncmp((const char *)buf + off, name, AICAM_PACK_NAME) == 0) {
            *data = buf + off + 72u;
            *n = (size_t)elen;
            return AICAM_OK;
        }
        off += need;
    }
    return AICAM_ERR_STATE;   /* 名字不存在：不当成空条目 */
}

aicam_status aicam_pack_verify(const uint8_t *buf, size_t len, int *entry_count,
                               uint8_t manifest_out[32], int *bad_index)
{
    size_t  off;
    int     count;
    int     idx;
    uint8_t calc[32];
    uint8_t stored[32];

    if (buf == NULL || entry_count == NULL || manifest_out == NULL || bad_index == NULL) {
        return AICAM_ERR_ARG;
    }
    *bad_index = -1;
    if (len < AICAM_PACK_HDR) {
        return AICAM_ERR_FORMAT;
    }
    if (memcmp(buf, "AICEVPK", 8u) != 0) {
        return AICAM_ERR_FORMAT;
    }
    {
        uint32_t ver = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8)
                     | ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
        if (ver != 1u) {
            return AICAM_ERR_UNSUPPORTED;
        }
    }
    count = (int)((uint32_t)buf[12] | ((uint32_t)buf[13] << 8)
                | ((uint32_t)buf[14] << 16) | ((uint32_t)buf[15] << 24));

    /* manifest 覆盖全部条目，先算后比；这一步一过，条数/顺序/内容都被钉住 */
    aicam_sha256(buf + AICAM_PACK_HDR, len - AICAM_PACK_HDR, calc);
    (void)memcpy(stored, buf + 16u, 32u);
    if (memcmp(calc, stored, 32u) != 0) {
        return AICAM_ERR_FORMAT;   /* bad_index 保持 -1 */
    }

    off = AICAM_PACK_HDR;
    idx = 0;
    while (off < len) {
        uint64_t elen;
        size_t   need;

        if (off + 72u > len) {
            *bad_index = idx;
            return AICAM_ERR_FORMAT;
        }
        elen = (uint64_t)buf[off + 32u] | ((uint64_t)buf[off + 33u] << 8)
             | ((uint64_t)buf[off + 34u] << 16) | ((uint64_t)buf[off + 35u] << 24)
             | ((uint64_t)buf[off + 36u] << 32) | ((uint64_t)buf[off + 37u] << 40)
             | ((uint64_t)buf[off + 38u] << 48) | ((uint64_t)buf[off + 39u] << 56);
        need = 72u + (size_t)elen;
        if ((uint64_t)(len - off - 72u) < elen || need < 72u) {
            *bad_index = idx;
            return AICAM_ERR_FORMAT;   /* 长度字段越界，不按它继续走 */
        }
        if (off + need > len) {
            *bad_index = idx;
            return AICAM_ERR_FORMAT;
        }
        aicam_sha256(buf + off + 72u, (size_t)elen, calc);
        if (memcmp(calc, buf + off + 40u, 32u) != 0) {
            *bad_index = idx;
            return AICAM_ERR_FORMAT;
        }
        off += need;
        idx++;
    }
    if (idx != count) {
        *bad_index = idx;   /* 头部条数与实际条目不一致 */
        return AICAM_ERR_FORMAT;
    }
    (void)memcpy(manifest_out, stored, 32u);
    *entry_count = count;
    return AICAM_OK;
}
