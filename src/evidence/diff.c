/* evidence/diff.c —— 对拍引擎（B-11） */
#include "evidence/diff.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "evidence/pack.h"
#include "evidence/replay.h"

const char *aicam_diff_stage_str(aicam_diff_stage s)
{
    switch (s) {
    case AICAM_DIFF_INPUT:
        return "采集/裁切";
    case AICAM_DIFF_DECODE:
        return "解码/缩放";
    case AICAM_DIFF_FORWARD:
        return "前向（权重/预处理/塔）";
    case AICAM_DIFF_TEMPLATE:
        return "模板";
    case AICAM_DIFF_METRIC:
        return "度量";
    case AICAM_DIFF_RULE:
        return "规则（阈值/条款）";
    case AICAM_DIFF_SAME:
    default:
        return "一致";
    }
}

static aicam_status entry(const uint8_t *buf, size_t len, const char *name,
                          const uint8_t **out, size_t *n)
{
    return aicam_pack_get(buf, len, name, out, n);
}

static void note(aicam_diff_report *r, const char *name, int ok, const char *detail)
{
    aicam_diff_item *it = &r->items[r->count++];
    (void)snprintf(it->name, sizeof it->name, "%s", name);
    it->ok = ok ? 1 : 0;
    (void)snprintf(it->detail, sizeof it->detail, "%s", detail);
    if (!ok) {
        r->all_same = 0;
    }
}

/* 逐行比较两份特征文本：不建缓冲区，边读边比，避免在审计机上再分配一份 d 维数组。
 * 返回值 1=完全相同；同时给出不同值的个数与最大绝对差。 */
static int cmp_features(const uint8_t *ta, size_t na, const uint8_t *tb, size_t nb,
                        int *n_diff, double *max_diff)
{
    size_t ia = 0u;
    size_t ib = 0u;
    int    same = 1;

    *n_diff = 0;
    *max_diff = 0.0;    while (ia < na || ib < nb) {
        char  la[64];
        char  lb[64];
        size_t la_len = 0u;
        size_t lb_len = 0u;
        double va;
        double vb;

        while (ia < na && ta[ia] != '\n' && la_len + 1u < sizeof la) {
            la[la_len++] = (char)ta[ia++];
        }
        while (ia < na && ta[ia] != '\n') {
            ia++;   /* 超长行：截断读入，但计数继续（下面是长度检查） */
        }
        if (ia < na && ta[ia] == '\n') {
            ia++;
        }
        while (ib < nb && tb[ib] != '\n' && lb_len + 1u < sizeof lb) {
            lb[lb_len++] = (char)tb[ib++];
        }
        while (ib < nb && tb[ib] != '\n') {
            ib++;
        }
        if (ib < nb && tb[ib] == '\n') {
            ib++;
        }
        la[la_len] = '\0';
        lb[lb_len] = '\0';
        if (la_len == 0u && lb_len == 0u) {
            continue;
        }
        {
            char *enda = NULL;
            char *endb = NULL;
            va = strtod(la, &enda);
            vb = strtod(lb, &endb);
            if (enda == la || endb == lb || !isfinite(va) || !isfinite(vb)) {
                same = 0;
                (*n_diff)++;
            } else if (va != vb) {
                double d = fabs(va - vb);
                same = 0;
                (*n_diff)++;
                if (d > *max_diff) {
                    *max_diff = d;
                }
            }
        }
    }
    return same;
}

/* 比对两份逐层指纹：返回首个分叉的下标（-1 表示一致），并给出总行数。
 * 行格式是 "<两位下标> <16 位十六进制>"，只为好读；真正比的是十六进制串本身。 */
static int cmp_trace(const uint8_t *ta, size_t na, const uint8_t *tb, size_t nb, int *lines)
{
    int  first = -1;
    int  idx = 0;
    int  n = 0;
    size_t ia = 0u;
    size_t ib = 0u;

    *lines = 0;
    while (ia < na || ib < nb) {
        char   la[32];
        char   lb[32];
        size_t la_len = 0u;
        size_t lb_len = 0u;

        while (ia < na && ta[ia] != '\n' && la_len + 1u < sizeof la) {
            la[la_len++] = (char)ta[ia++];
        }
        while (ia < na && ta[ia] != '\n') {
            ia++;
        }
        if (ia < na && ta[ia] == '\n') {
            ia++;
        }
        while (ib < nb && tb[ib] != '\n' && lb_len + 1u < sizeof lb) {
            lb[lb_len++] = (char)tb[ib++];
        }
        while (ib < nb && tb[ib] != '\n') {
            ib++;
        }
        if (ib < nb && tb[ib] == '\n') {
            ib++;
        }
        la[la_len] = '\0';
        lb[lb_len] = '\0';
        if (la_len == 0u && lb_len == 0u) {
            continue;
        }
        if (first < 0 && (la_len != lb_len || memcmp(la, lb, la_len) != 0)) {
            first = idx;
        }
        idx++;
        n++;
    }
    *lines = n;
    return first;
}

aicam_status aicam_diff_packs(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen,
                              aicam_diff_report *r)
{
    const uint8_t *fa;
    const uint8_t *fb;
    const uint8_t *ua;
    const uint8_t *ub;
    const uint8_t *ta;
    const uint8_t *tb;
    const uint8_t *ja;
    const uint8_t *jb;
    size_t         nfa = 0u;
    size_t         nfb = 0u;
    size_t         nua = 0u;
    size_t         nub = 0u;
    size_t         nta = 0u;
    size_t         ntb = 0u;
    size_t         nja = 0u;
    size_t         njb = 0u;
    aicam_record   ra;
    aicam_record   rb;
    int            cnt = 0;
    uint8_t        man[32];
    int            bad = -1;
    aicam_status   st;
    char           detail[AICAM_DIFF_DETAIL];
    const char    *fname = "frame.jpg";

    if (a == NULL || b == NULL || r == NULL) {
        return AICAM_ERR_ARG;
    }
    (void)memset(r, 0, sizeof *r);
    r->stage = AICAM_DIFF_SAME;
    r->all_same = 1;

    st = aicam_pack_verify(a, alen, &cnt, man, &bad);
    if (st != AICAM_OK) {
        return AICAM_ERR_FORMAT;   /* A 侧坏包：先修包，比对没有意义 */
    }
    st = aicam_pack_verify(b, blen, &cnt, man, &bad);
    if (st != AICAM_OK) {
        return AICAM_ERR_FORMAT;
    }
    /* 帧条目：全包比原帧字节，轻包（--pack-light）只有 frame.sha256。
     * 两个轻包对拍时比的是帧摘要——那正是"这帧有没有被换过"的证据，不是退而求其次。 */
    if (entry(a, alen, "frame.jpg", &fa, &nfa) != AICAM_OK) {
        if (entry(a, alen, "frame.sha256", &fa, &nfa) != AICAM_OK
            || entry(b, blen, "frame.sha256", &fb, &nfb) != AICAM_OK) {
            return AICAM_ERR_FORMAT;
        }
        fname = "frame.sha256";
    } else if (entry(b, blen, "frame.jpg", &fb, &nfb) != AICAM_OK) {
        return AICAM_ERR_FORMAT;   /* 一边全包一边轻包：main 已先挡，这里兜底 */
    }
    if (entry(a, alen, "features.txt", &ua, &nua) != AICAM_OK ||
        entry(b, blen, "features.txt", &ub, &nub) != AICAM_OK ||
        entry(a, alen, "template.sha256", &ta, &nta) != AICAM_OK ||
        entry(b, blen, "template.sha256", &tb, &ntb) != AICAM_OK ||
        entry(a, alen, "decision.json", &ja, &nja) != AICAM_OK ||
        entry(b, blen, "decision.json", &jb, &njb) != AICAM_OK) {
        return AICAM_ERR_FORMAT;   /* 缺条目：不是同一代格式，直接说不能比 */
    }
    st = aicam_record_parse((const char *)ja, &ra);
    if (st == AICAM_OK) {
        st = aicam_record_parse((const char *)jb, &rb);
    }
    if (st != AICAM_OK) {
        return AICAM_ERR_FORMAT;
    }

    /* 1. 输入帧 */
    {
        int same = (nfa == nfb) && (memcmp(fa, fb, nfa) == 0);
        (void)snprintf(detail, sizeof detail, "%zu vs %zu 字节%s", nfa, nfb,
                       same ? "，逐字节相同" : "，内容不同");
        note(r, fname, same, detail);
        if (!same) {
            r->stage = AICAM_DIFF_INPUT;
        }
    }

    /* 2. 帧哈希（同字节不同哈希 ⇒ 解码或缩放实现不同） */
    {
        int same = strcmp(ra.frame_hash, rb.frame_hash) == 0;
        (void)snprintf(detail, sizeof detail, "%s vs %s", ra.frame_hash, rb.frame_hash);
        note(r, "frame_hash", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_DECODE;
        }
    }

    /* 3. ROI 口径：帧相同但只看不同区域，两份量值不在同一个尺子上，结论不可比 */
    {
        int same = strcmp(ra.roi, rb.roi) == 0;
        if (same) {
            (void)snprintf(detail, sizeof detail, "%s",
                           (ra.roi[0] == '\0') ? "都按整帧" : ra.roi);
        } else {
            (void)snprintf(detail, sizeof detail, "%s vs %s",
                           (ra.roi[0] == '\0') ? "整帧" : ra.roi,
                           (rb.roi[0] == '\0') ? "整帧" : rb.roi);
        }
        note(r, "roi", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_INPUT;   /* ROI 属于采集/裁切口径，不属前向 */
        }
    }

    /* 4. 逐层指纹（可选条目：老包没有），先定位到第几层，再看最终特征 */
    {
        const uint8_t *tra_a = NULL;
        const uint8_t *tra_b = NULL;
        size_t         n_tra_a = 0u;
        size_t         n_tra_b = 0u;

        if (entry(a, alen, "trace.txt", &tra_a, &n_tra_a) == AICAM_OK &&
            entry(b, blen, "trace.txt", &tra_b, &n_tra_b) == AICAM_OK) {
            int lines = 0;
            int first = cmp_trace(tra_a, n_tra_a, tra_b, n_tra_b, &lines);
            int same = (first < 0);
            if (same) {
                (void)snprintf(detail, sizeof detail, "%d 层逐层一致", lines);
            } else if (first == 0) {
                (void)snprintf(detail, sizeof detail, "patch embed 起就分叉（前 %d 层）", lines);
            } else if (first >= lines - 1) {
                (void)snprintf(detail, sizeof detail, "前 %d 层一致，pooled 起分叉", first);
            } else {
                (void)snprintf(detail, sizeof detail, "第 %d 层首次分叉（共 %d 层）", first,
                               lines - 2);
            }
            note(r, "trace.txt", same, detail);
            if (!same && r->stage == AICAM_DIFF_SAME) {
                r->stage = AICAM_DIFF_FORWARD;
            }
        }
    }

    /* 5. 特征 */
    {
        int    n_diff = 0;
        double max_diff = 0.0;
        int    same = cmp_features(ua, nua, ub, nub, &n_diff, &max_diff);
        (void)snprintf(detail, sizeof detail, "%d 个值不同，最大差 %.3g", n_diff, max_diff);
        if (same) {
            (void)snprintf(detail, sizeof detail, "逐值相同");
        }
        note(r, "features.txt", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_FORWARD;
        }
    }

    /* 6. 模板 */
    {
        int same = (nta == ntb) && (memcmp(ta, tb, nta) == 0);
        if (same) {
            (void)snprintf(detail, sizeof detail, "同一份模板（%.12s…）", (const char *)ta);
        } else {
            (void)snprintf(detail, sizeof detail, "%.12s… vs %.12s…", (const char *)ta,
                           (const char *)tb);
        }
        note(r, "template.sha256", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_TEMPLATE;
        }
    }

    /* 7. 距离 */
    {
        int same = (ra.measured == rb.measured);
        (void)snprintf(detail, sizeof detail, "%.9g vs %.9g", ra.measured, rb.measured);
        note(r, "measured", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_METRIC;
        }
    }

    /* 8. 规则口径 */
    {
        int same = (ra.limit == rb.limit) && (strcmp(ra.clause, rb.clause) == 0) &&
                   (strcmp(ra.stage, rb.stage) == 0);
        (void)snprintf(detail, sizeof detail, "limit %.6g/%.6g 条款 %s/%s", ra.limit, rb.limit,
                       ra.clause, rb.clause);
        note(r, "rule", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_RULE;
        }
    }

    /* 9. 结论 */
    {
        int same = strcmp(ra.verdict, rb.verdict) == 0;
        (void)snprintf(detail, sizeof detail, "%s vs %s", ra.verdict, rb.verdict);
        note(r, "verdict", same, detail);
        if (!same && r->stage == AICAM_DIFF_SAME) {
            r->stage = AICAM_DIFF_RULE;   /* 量值一致却结论不同，只能是规则应用 */
        }
    }

    return AICAM_OK;
}
