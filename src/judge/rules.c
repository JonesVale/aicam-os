/* judge/rules.c —— 规则集解析（A-11）
 *
 * 只有一种写法能被接受，不做"宽容解析"：容忍一种写法意味着同一份标准有两种表达，
 * 两种表达会算出两个结论，而复核的意义恰恰是"同一份标准只有一种解释"。
 */
#include "judge/rules.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_CAP 512

/* 编号与条款号只许这几类字符：出现在 JSON 里、也出现在证据文件名里，
 * 留着空格和引号迟早出事。 */
static int charset_ok(const char *s, const char *extra)
{
    const char *p;
    if (s == NULL || s[0] == '\0') {
        return 0;
    }
    for (p = s; *p != '\0'; p++) {
        if (isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-') {
            continue;
        }
        if (extra != NULL && strchr(extra, *p) != NULL) {
            continue;
        }
        return 0;
    }
    return 1;
}

/* 规则文件所在目录；相对模板路径按它解析 */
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
    if (n == 0u) {           /* "/rules.txt" → 根目录 */
        n = 1u;
    }
    if (n >= cap) {
        n = cap - 1u;
    }
    (void)memcpy(out, path, n);
    out[n] = '\0';
}

static aicam_status resolve_path(const char *base, const char *rel, char *out)
{
    size_t bl;
    size_t rl;

    if (rel[0] == '/') {
        size_t n = strlen(rel);
        if (n >= AICAM_RULE_PATH_CAP) {
            return AICAM_ERR_FORMAT;
        }
        (void)memcpy(out, rel, n + 1u);
        return AICAM_OK;
    }
    bl = strlen(base);
    rl = strlen(rel);
    if (bl + 1u + rl >= AICAM_RULE_PATH_CAP) {
        return AICAM_ERR_FORMAT;
    }
    (void)memcpy(out, base, bl);
    out[bl] = '/';
    (void)memcpy(out + bl + 1u, rel, rl + 1u);   /* 连结尾 NUL 一起搬 */
    return AICAM_OK;
}

/* 按空白切词；返回词数，> cap 时返回 cap+1 表示"太多" */
static int tokenize(char *line, char *tok[], int cap)
{
    int   n = 0;
    char *p = line;

    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') {
            *p = '\0';
            p++;
        }
        if (*p == '\0') {
            break;
        }
        if (n == cap) {
            return cap + 1;
        }
        tok[n] = p;
        n++;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
    }
    return n;
}

aicam_status aicam_rules_load(aicam_rules *rs, const char *path)
{
    FILE       *fp;
    char        line[LINE_CAP];
    char        base[AICAM_RULE_PATH_CAP];

    if (rs == NULL || path == NULL) {
        return AICAM_ERR_ARG;
    }
    (void)memset(rs, 0, sizeof *rs);

    fp = fopen(path, "rb");
    if (fp == NULL) {
        return AICAM_ERR_IO;
    }
    dir_of(path, base, sizeof base);

    while (fgets(line, (int)sizeof line, fp) != NULL) {
        char  *tok[6];
        char  *trim = line;
        int    n;
        size_t len;

        len = strlen(line);
        /* 行尾必须是 \n 或已到文件结束，否则说明这一行比缓冲还长 */
        if (len == sizeof line - 1u && line[len - 1u] != '\n' && !feof(fp)) {
            (void)fclose(fp);
            return AICAM_ERR_FORMAT;
        }
        while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0u || trim[0] == '#') {
            continue;
        }
        if (strncmp(trim, "standard ", 9) == 0) {
            char *s = trim + 9;
            /* 标准名允许空格，但不许控制字符和引号：它会进 manifest 文本 */
            char *p;
            for (p = s; *p != '\0'; p++) {
                if ((unsigned char)*p < 0x20 || *p == '"' || *p == '\\') {
                    (void)fclose(fp);
                    return AICAM_ERR_FORMAT;
                }
            }
            if (rs->standard[0] != '\0') {
                (void)fclose(fp);
                return AICAM_ERR_STATE;   /* 标准名绑两次，冲突 */
            }
            if (strlen(s) + 1u > AICAM_RULE_STD_CAP) {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }
            (void)snprintf(rs->standard, AICAM_RULE_STD_CAP, "%s", s);
            continue;
        }

        n = tokenize(trim, tok, 6);
        if (n != 5 && n != 6) {
            (void)fclose(fp);
            return AICAM_ERR_FORMAT;
        }
        if (rs->count >= AICAM_RULES_MAX) {
            (void)fclose(fp);
            return AICAM_ERR_FORMAT;
        }

        {
            aicam_rule *r = &rs->rules[rs->count];
            char       *end = NULL;
            int         j;

            if (!charset_ok(tok[0], NULL) || strlen(tok[0]) + 1u > AICAM_RULE_ID_CAP) {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }
            for (j = 0; j < rs->count; j++) {
                if (strcmp(rs->rules[j].id, tok[0]) == 0) {
                    (void)fclose(fp);
                    return AICAM_ERR_STATE;   /* 同一编号两条规则，结论会打架 */
                }
            }
            (void)snprintf(r->id, AICAM_RULE_ID_CAP, "%s", tok[0]);

            if (strcmp(tok[1], "l2") == 0) {
                r->metric = AICAM_METRIC_L2;
            } else if (strcmp(tok[1], "cosine") == 0) {
                r->metric = AICAM_METRIC_COSINE;
            } else {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }

            errno = 0;
            r->threshold = strtod(tok[2], &end);
            /* 阈值必须是有意义的正数：0 等于"永远合格"，那不是一个判据 */
            if (end == tok[2] || *end != '\0' || errno != 0 || !isfinite(r->threshold) ||
                r->threshold <= 0.0 || r->threshold > 1e6) {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }

            if (!charset_ok(tok[4], "()/:")) {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }
            if (strlen(tok[4]) + 1u > AICAM_RULE_CLAUSE_CAP) {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }
            (void)snprintf(r->clause, AICAM_RULE_CLAUSE_CAP, "%s", tok[4]);

            if (resolve_path(base, tok[3], r->tmpl_path) != AICAM_OK) {
                (void)fclose(fp);
                return AICAM_ERR_FORMAT;
            }

            /* 可选的第六字段：roi=x,y,w,h。写法只认这一种前缀，
             * 别的写法一律拒绝——同一份标准不该有两种表达（解析器宽容一次，
             * 后面就会有两种"看起来一样"的规则集算出两个结论）。 */
            r->has_roi = 0;
            if (n == 6) {
                aicam_roi roi;
                if (strncmp(tok[5], "roi=", 4) != 0) {
                    (void)fclose(fp);
                    return AICAM_ERR_FORMAT;
                }
                if (aicam_roi_parse(tok[5] + 4, &roi) != AICAM_OK
                    || aicam_roi_is_full(&roi)) {
                    /* 越界/含糊拒绝；全帧也拒绝——写全帧等于没写，留着只会让人以为有 ROI */
                    (void)fclose(fp);
                    return AICAM_ERR_FORMAT;
                }
                r->roi = roi;
                r->has_roi = 1;
            }
            rs->count++;
        }
    }
    if (ferror(fp)) {
        (void)fclose(fp);
        return AICAM_ERR_IO;
    }
    (void)fclose(fp);

    if (rs->count == 0) {
        return AICAM_ERR_FORMAT;   /* 没有规则，等于没有标准 */
    }
    return AICAM_OK;
}
