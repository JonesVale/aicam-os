/* evidence/replay.c —— B-10 复现器（解析记录 + 逐项比对） */
#include "evidence/replay.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 在 json 里找 "key": 之后的值起点；找不到返回 NULL。
 * 这个解析器只服务于我们自己的输出格式（键序固定、无嵌套），
 * 它不假装是通用 JSON 解析器——把范围写死，才不会在别处被误用。 */
static const char *find_key(const char *json, const char *key)
{
    char pat[40];
    size_t kl = strlen(key);

    if (kl + 3u >= sizeof pat) {
        return NULL;
    }
    pat[0] = '"';
    (void)memcpy(pat + 1, key, kl);
    pat[kl + 1] = '"';
    pat[kl + 2] = ':';
    pat[kl + 3] = '\0';

    {
        const char *p = strstr(json, pat);
        /* pat 覆盖到冒号；值从冒号后一位开始 */
        return (p == NULL) ? NULL : p + kl + 3;
    }
}

static int read_double(const char *json, const char *key, double *out)
{
    const char *p = find_key(json, key);
    char       *end = NULL;
    double      v;

    if (p == NULL) {
        return 0;
    }
    v = strtod(p, &end);
    if (end == p || !isfinite(v)) {
        return 0;
    }
    *out = v;
    return 1;
}

/* 读一个字符串字段：只接受双引号串，遇转义中止（我们的记录里这些字段不含转义） */
static int read_str(const char *json, const char *key, char *out, size_t cap)
{
    const char *p = find_key(json, key);
    size_t      len = 0;

    if (p == NULL || *p != '"' || cap == 0u) {
        return 0;
    }
    p++;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\' || len + 1u >= cap) {
            return 0;   /* 出现转义或放不下：不猜，直接判为不可解析 */
        }
        out[len++] = *p++;
    }
    if (*p != '"') {
        return 0;
    }
    out[len] = '\0';
    return 1;
}

aicam_status aicam_record_parse(const char *json, aicam_record *rec)
{
    if (json == NULL || rec == NULL) {
        return AICAM_ERR_ARG;
    }
    (void)memset(rec, 0, sizeof *rec);
    if (!read_str(json, "verdict", rec->verdict, sizeof rec->verdict)
        || !read_double(json, "measured", &rec->measured)
        || !read_double(json, "limit", &rec->limit)
        || !read_str(json, "clause", rec->clause, sizeof rec->clause)
        || !read_str(json, "stage", rec->stage, sizeof rec->stage)
        || !read_str(json, "frame_hash", rec->frame_hash, sizeof rec->frame_hash)
        || !read_str(json, "tensor_chain", rec->tensor_chain, sizeof rec->tensor_chain)) {
        return AICAM_ERR_FORMAT;
    }
    if (strcmp(rec->verdict, "OK") != 0 && strcmp(rec->verdict, "NG") != 0
        && strcmp(rec->verdict, "HOLD") != 0) {
        return AICAM_ERR_FORMAT;
    }
    /* roi 是可选的：老包没有这个键，有键但读不出（转义/超长）则视为坏包 */
    {
        char tmp[64];
        if (read_str(json, "roi", tmp, sizeof tmp)) {
            (void)memcpy(rec->roi, tmp, sizeof tmp);
        } else if (find_key(json, "roi") != NULL) {
            return AICAM_ERR_FORMAT;
        }
    }
    return AICAM_OK;
}

void aicam_replay_reset(aicam_replay_report *r)
{
    if (r != NULL) {
        (void)memset(r, 0, sizeof *r);
        r->all_ok = 1;
    }
}

aicam_status aicam_replay_note(aicam_replay_report *r, const char *name, int ok,
                               const char *detail)
{
    aicam_replay_item *it;

    if (r == NULL || name == NULL) {
        return AICAM_ERR_ARG;
    }
    if (r->count >= AICAM_REPLAY_MAX) {
        return AICAM_ERR_NOMEM;
    }
    it = &r->items[r->count++];
    (void)snprintf(it->name, sizeof it->name, "%s", name);
    it->ok = ok ? 1 : 0;
    (void)snprintf(it->detail, sizeof it->detail, "%s", (detail != NULL) ? detail : "");
    if (!ok) {
        r->all_ok = 0;
    }
    return AICAM_OK;
}

aicam_status aicam_replay_features(const uint8_t *txt, size_t n, const float *cur, int d,
                                   double *max_diff, int *n_diff)
{
    size_t off = 0u;
    int    i = 0;
    double worst = 0.0;
    int    diff = 0;

    if (txt == NULL || cur == NULL || d <= 0 || max_diff == NULL || n_diff == NULL) {
        return AICAM_ERR_ARG;
    }
    while (off < n && i < d) {
        char   line[64];
        size_t len = 0u;
        char  *end = NULL;
        float  v;

        while (off < n && txt[off] != '\n') {
            if (len + 1u >= sizeof line) {
                return AICAM_ERR_FORMAT;
            }
            line[len++] = (char)txt[off++];
        }
        if (off < n) {
            off++;   /* 跳过换行 */
        }
        line[len] = '\0';
        if (len == 0u) {
            continue;
        }
        v = (float)strtod(line, &end);
        if (end == line || !isfinite((double)v)) {
            return AICAM_ERR_FORMAT;
        }
        {
            double dv = fabs((double)v - (double)cur[i]);
            if (dv > worst) {
                worst = dv;
            }
            if (v != cur[i]) {
                diff++;
            }
        }
        i++;
    }
    if (i != d) {
        return AICAM_ERR_FORMAT;   /* 记录里的维度与模型对不上 */
    }
    *max_diff = worst;
    *n_diff = diff;
    return AICAM_OK;
}
