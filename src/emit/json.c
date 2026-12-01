/* emit/json.c —— 判定记录的 JSON 输出（A-10） */
#include "emit/json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    overflow;
} sink;

static void put(sink *s, const char *text)
{
    size_t n = strlen(text);
    if (s->overflow) {
        return;
    }
    if (s->len + n >= s->cap) {
        s->overflow = 1;
        return;
    }
    (void)memcpy(s->buf + s->len, text, n);
    s->len += n;
    s->buf[s->len] = '\0';
}

/* 只转义 JSON 必须转义的字符；其它控制字符走 \u00XX */
static void put_escaped(sink *s, const char *text)
{
    const char *p = text;

    while (*p != '\0') {
        char tmp[8];
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            tmp[0] = '\\';
            tmp[1] = (char)c;
            tmp[2] = '\0';
            put(s, tmp);
        } else if (c == '\n') {
            put(s, "\\n");
        } else if (c == '\r') {
            put(s, "\\r");
        } else if (c == '\t') {
            put(s, "\\t");
        } else if (c < 0x20u) {
            (void)snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)c);
            put(s, tmp);
        } else {
            tmp[0] = (char)c;
            tmp[1] = '\0';
            put(s, tmp);
        }
        p++;
    }
}

static void put_str_field(sink *s, const char *key, const char *value)
{
    put(s, ",\"");
    put(s, key);
    put(s, "\":\"");
    put_escaped(s, value);
    put(s, "\"");
}

static void put_num_field(sink *s, const char *key, double value, const char *if_bad)
{
    char tmp[64];
    put(s, ",\"");
    put(s, key);
    put(s, "\":");
    if (!isfinite(value)) {
        put(s, if_bad);
        return;
    }
    (void)snprintf(tmp, sizeof tmp, "%.9g", value);
    put(s, tmp);
}

static void put_hex_field(sink *s, const char *key, uint64_t value)
{
    char tmp[40];
    (void)snprintf(tmp, sizeof tmp, "\"0x%016llx\"", (unsigned long long)value);
    put(s, ",\"");
    put(s, key);
    put(s, "\":");
    put(s, tmp);
}

aicam_status aicam_emit_decision(const aicam_decision *d, char *buf, size_t cap)
{
    sink s;

    if (d == NULL || buf == NULL || cap < 2u) {
        return AICAM_ERR_ARG;
    }
    s.buf = buf;
    s.cap = cap;
    s.len = 0;
    s.overflow = 0;
    buf[0] = '\0';

    put(&s, "{\"schema\":\"aicam.decision/1\"");
    put_str_field(&s, "frame_id", d->frame_id);
    put_str_field(&s, "verdict", aicam_verdict_str(d->rule.verdict));
    put_str_field(&s, "rule_id", d->rule.rule_id);
    put_str_field(&s, "clause", d->rule.clause);
    switch (d->rule.cmp) {
    case AICAM_CMP_GE:
        put_str_field(&s, "cmp", ">=");
        break;
    case AICAM_CMP_LE:
        put_str_field(&s, "cmp", "<=");
        break;
    case AICAM_CMP_ABS_GE:
        put_str_field(&s, "cmp", "|x|>=");
        break;
    default:
        put_str_field(&s, "cmp", "?");
        break;
    }
    put_num_field(&s, "measured", d->rule.measured, "null");
    put_num_field(&s, "limit", d->rule.limit, "null");
    put_str_field(&s, "stage", d->stage);
    put_str_field(&s, "kernel", d->kernel);
    /* ROI 只在非全帧时出现：全帧等于"没有 ROI"，写了会让老包与新包在同一帧上看起来不同 */
    if (d->roi[0] != '\0') {
        put_str_field(&s, "roi", d->roi);
    }
    put_hex_field(&s, "frame_hash", d->frame_hash);
    put_hex_field(&s, "tensor_chain", d->tensor_chain);
    /* B-05：权重指纹只在真有一份权重时出现；空串意味着"没有权重参与"，
     * 写 "" 会让审计误以为权重缺了记录 */
    if (d->weight_sha256[0] != '\0') {
        put_str_field(&s, "weight_sha256", d->weight_sha256);
    }
    put(&s, "}");

    if (s.overflow) {
        buf[0] = '\0';
        return AICAM_ERR_NOMEM;
    }
    return AICAM_OK;
}
