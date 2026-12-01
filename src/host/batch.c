/* host/batch.c —— 批次清单解析与耗时百分位（A-12 宿主侧） */
#include "host/batch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_CAP 512

static void dir_of(const char *path, char *out, size_t cap)
{
    const char *slash = strrchr(path, '/');
    size_t      n;

    if (slash == NULL) {
        out[0] = '.';
        out[1] = '\0';
        return;
    }
    n = (size_t)(slash - path);
    if (n == 0u) {
        n = 1u;
    }
    if (n >= cap) {
        n = cap - 1u;
    }
    (void)memcpy(out, path, n);
    out[n] = '\0';
}

static aicam_status build_path(const char *base, const char *rel, char *out)
{
    size_t bl = strlen(base);
    size_t rl = strlen(rel);

    if (rel[0] == '/') {
        if (rl >= AICAM_BATCH_PATH_CAP) {
            return AICAM_ERR_FORMAT;
        }
        (void)memcpy(out, rel, rl + 1u);
        return AICAM_OK;
    }
    if (bl + 1u + rl >= AICAM_BATCH_PATH_CAP) {
        return AICAM_ERR_FORMAT;
    }
    (void)memcpy(out, base, bl);
    out[bl] = '/';
    (void)memcpy(out + bl + 1u, rel, rl + 1u);
    return AICAM_OK;
}

/* 取一行里真正的内容：去行尾换行、去首尾空白、跳过空行与注释。
 * 返回 0 表示这一行没有内容；返回 -1 表示这一行超长（不可截断处理）。 */
static int take_line(char *line, char **out)
{
    size_t len = strlen(line);
    char  *p;

    if (len >= LINE_CAP - 1u && line[len - 1u] != '\n') {
        return -1;   /* 缓冲被写满且没有换行：这一行比 512 字节还长 */
    }
    while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
        line[--len] = '\0';
    }
    p = line;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    /* 行尾空白也要去：从表格导出的清单常带空格，截出来会变成打不开的文件名 */
    {
        size_t n = strlen(p);
        while (n > 0u && (p[n - 1u] == ' ' || p[n - 1u] == '\t')) {
            p[--n] = '\0';
        }
    }
    if (p[0] == '\0' || p[0] == '#') {
        return 0;
    }
    *out = p;
    return 1;
}

aicam_status aicam_batch_load(aicam_arena *a, aicam_batch *b, const char *manifest)
{
    FILE       *fp;
    char        line[LINE_CAP];
    char        base[AICAM_BATCH_PATH_CAP];
    aicam_status st;
    int          count = 0;

    if (a == NULL || b == NULL || manifest == NULL) {
        return AICAM_ERR_ARG;
    }
    b->items = NULL;
    b->count = 0;

    fp = fopen(manifest, "rb");
    if (fp == NULL) {
        return AICAM_ERR_IO;
    }
    dir_of(manifest, base, sizeof base);

    /* 第一遍只数条目：先知道要多少内存，才不会因为"预留上限"把竞技场吃光 */
    while (fgets(line, (int)sizeof line, fp) != NULL) {
        char *path = NULL;
        int   r = take_line(line, &path);
        (void)path;
        if (r < 0) {
            (void)fclose(fp);
            return AICAM_ERR_FORMAT;
        }
        if (r == 0) {
            continue;
        }
        count++;
        if (count > AICAM_BATCH_MAX) {
            (void)fclose(fp);
            return AICAM_ERR_FORMAT;   /* 超上限整份拒绝，不静默丢帧 */
        }
    }
    if (ferror(fp)) {
        (void)fclose(fp);
        return AICAM_ERR_IO;
    }
    if (count == 0) {
        (void)fclose(fp);
        return AICAM_ERR_FORMAT;
    }
    if (fseek(fp, 0L, SEEK_SET) != 0) {
        (void)fclose(fp);
        return AICAM_ERR_IO;
    }

    b->items = (aicam_batch_item *)aicam_arena_alloc(
        a, (size_t)count * sizeof(aicam_batch_item), 8u);
    if (b->items == NULL) {
        (void)fclose(fp);
        return AICAM_ERR_NOMEM;
    }

    /* 第二遍填路径与候选后缀 */
    while (fgets(line, (int)sizeof line, fp) != NULL && b->count < count) {
        char *path = NULL;
        char *tail;
        char *tok;
        aicam_batch_item *it;

        if (take_line(line, &path) <= 0) {
            continue;
        }
        it = &b->items[b->count];
        it->label[0] = '\0';
        it->has_roi = 0;
        it->roi.x = 0.0;
        it->roi.y = 0.0;
        it->roi.w = 1.0;
        it->roi.h = 1.0;

        /* 第一个空白之后是候选后缀；路径本身可以含空格（取帧目录里常有），
         * 所以只在"后缀必须以 roi= 或 id= 开头"时才切——切错会把文件名截断。 */
        tail = strpbrk(path, " \t");
        if (tail != NULL) {
            char *sp = tail;   /* 记住空格位置：认不出后缀时要按原位还回去 */
            *tail = '\0';
            tail++;
            tok = tail;
            while (*tok == ' ' || *tok == '\t') {
                tok++;
            }
            if (strncmp(tok, "roi=", 4) != 0 && strncmp(tok, "id=", 3) != 0) {
                *sp = ' ';   /* 不是后缀：把空格还回去，整行按路径处理 */
                tok = NULL;
            }
        } else {
            tok = NULL;
        }

        st = build_path(base, path, it->path);
        if (st != AICAM_OK) {
            (void)fclose(fp);
            return st;
        }

        while (tok != NULL && *tok != '\0') {
            char *end = tok;
            while (*end != '\0' && *end != ' ' && *end != '\t') {
                end++;
            }
            if (*end != '\0') {
                *end = '\0';
                end++;
            }
            if (strncmp(tok, "roi=", 4) == 0) {
                st = aicam_roi_parse(tok + 4, &it->roi);
                if (st != AICAM_OK) {
                    (void)fclose(fp);
                    return AICAM_ERR_FORMAT;   /* 坐标含糊整份拒绝，不"大概裁一块" */
                }
                it->has_roi = !aicam_roi_is_full(&it->roi);
            } else if (strncmp(tok, "id=", 3) == 0) {
                size_t n = strlen(tok + 3);
                if (n == 0u || n >= sizeof it->label) {
                    (void)fclose(fp);
                    return AICAM_ERR_FORMAT;
                }
                (void)memcpy(it->label, tok + 3, n + 1u);
            } else {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;   /* 认不出的后缀：报错，不静默忽略 */
            }
            tok = end;
            while (*tok == ' ' || *tok == '\t') {
                tok++;
            }
        }
        b->count++;
    }
    if (ferror(fp)) {
        (void)fclose(fp);
        return AICAM_ERR_IO;
    }
    (void)fclose(fp);

    if (b->count != count) {
        return AICAM_ERR_INTERNAL;   /* 两遍数出来的条目数不一致，说明读文件不稳定 */
    }
    return AICAM_OK;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    if (x < y) {
        return -1;
    }
    if (x > y) {
        return 1;
    }
    return 0;
}

void aicam_batch_percentiles(double *samples, int n, double *p50, double *p95)
{
    int idx50;
    int idx95;

    if (p50 != NULL) {
        *p50 = 0.0;
    }
    if (p95 != NULL) {
        *p95 = 0.0;
    }
    if (samples == NULL || n <= 0) {
        return;
    }
    qsort(samples, (size_t)n, sizeof(double), cmp_double);

    /* 最近秩：P50 取 ceil(0.5n)，P95 取 ceil(0.95n)，都落在真实样本上 */
    idx50 = (int)(((double)n * 0.5) + 0.999);
    idx95 = (int)(((double)n * 0.95) + 0.999);
    if (idx50 < 1) {
        idx50 = 1;
    }
    if (idx50 > n) {
        idx50 = n;
    }
    if (idx95 < 1) {
        idx95 = 1;
    }
    if (idx95 > n) {
        idx95 = n;
    }
    if (p50 != NULL) {
        *p50 = samples[idx50 - 1];
    }
    if (p95 != NULL) {
        *p95 = samples[idx95 - 1];
    }
}
