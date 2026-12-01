/* test/unit/test_rules.c —— 规则集解析的钉子
 *
 * 规则集是本项目里唯一一处"人写的文本直接决定判定结论"的地方，
 * 所以这里测的重点不是"能读"，而是"错一处必须整份拒绝"。
 */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "judge/rules.h"

static char *g_cur;   /* 当前临时文件路径，make_file 用 */

static void make_file(const char *path, const char *text)
{
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (fp != NULL) {
        (void)fputs(text, fp);
        (void)fclose(fp);
    }
    g_cur = (char *)path;
}

int main(void)
{
    aicam_rules  rs;
    aicam_status st;
    const char  *tmp = "/tmp/aicam_rules_test.txt";
    int          i;

    /* 正常的一份：注释、空行、标准名、两条规则、tab 分隔也要认 */
    make_file(tmp,
              "# aicam.rules/1\n"
              "\n"
              "standard GB/T 12345-2020 字符核对\n"
              "R-4.2-char  cosine  0.999900  clip_tiny_template.aicw  4.2.1\n"
              "R-5.1-l2\tl2\t0.25\tsub/dir/x.aicw\t5.1\n");
    st = aicam_rules_load(&rs, tmp);
    CHECK_EQ_INT(st, AICAM_OK);
    CHECK_EQ_INT(rs.count, 2);
    CHECK(strcmp(rs.standard, "GB/T 12345-2020 字符核对") == 0);
    CHECK(strcmp(rs.rules[0].id, "R-4.2-char") == 0);
    CHECK_EQ_INT(rs.rules[0].metric, AICAM_METRIC_COSINE);
    CHECK(rs.rules[0].threshold > 0.9998 && rs.rules[0].threshold < 1.0000);
    CHECK(strcmp(rs.rules[0].clause, "4.2.1") == 0);
    /* 相对模板路径必须按规则文件所在目录解析 */
    CHECK(strcmp(rs.rules[0].tmpl_path, "/tmp/clip_tiny_template.aicw") == 0);
    CHECK(strcmp(rs.rules[1].tmpl_path, "/tmp/sub/dir/x.aicw") == 0);
    CHECK_EQ_INT(rs.rules[1].metric, AICAM_METRIC_L2);
    CHECK(rs.rules[1].threshold > 0.2499 && rs.rules[1].threshold < 0.2501);

    /* 绝对模板路径原样保留 */
    make_file(tmp, "R-a cosine 1.0 /opt/tmpl/a.aicw 4.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_OK);
    CHECK(strcmp(rs.rules[0].tmpl_path, "/opt/tmpl/a.aicw") == 0);

    /* 编号重复：两条规则同一个 id，结论会打架 */
    make_file(tmp, "R-a cosine 1.0 a.aicw 4.1\nR-a l2 0.5 b.aicw 4.2\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_STATE);

    /* 标准名绑两次：同一份规则集声明两个标准，是口径冲突不是笔误 */
    make_file(tmp, "standard A-1\nstandard B-2\nR-a cosine 1.0 a.aicw 4.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_STATE);

    /* 度量只认 l2 / cosine */
    make_file(tmp, "R-a l1 0.5 a.aicw 4.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 阈值 0 等于"永远合格"，不是判据 */
    make_file(tmp, "R-a cosine 0 a.aicw 4.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 阈值带垃圾尾巴 */
    make_file(tmp, "R-a cosine 0.9x a.aicw 4.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 字段数不对（少一个 / 多一个） */
    make_file(tmp, "R-a cosine 0.9 a.aicw\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);
    make_file(tmp, "R-a cosine 0.9 a.aicw 4.1 extra\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 编号里带引号 / 空格类字符：会进 JSON 和证据文件名，直接拒绝 */
    make_file(tmp, "R\"a cosine 0.9 a.aicw 4.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 条款号超长（>15 字符）不许截断，直接报错 */
    make_file(tmp, "R-a cosine 0.9 a.aicw 4.2.1.1.1.1.1.1.1\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 一条规则都没有：没有规则等于没有标准 */
    make_file(tmp, "# only comments\n\n");
    CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

    /* 文件不存在 */
    CHECK_EQ_INT(aicam_rules_load(&rs, "/tmp/definitely-not-here.rules"), AICAM_ERR_IO);

    /* 超过上限（16 条）：不静默丢弃第 17 条 */
    {
        FILE *fp = fopen(tmp, "wb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            for (i = 0; i < AICAM_RULES_MAX + 1; i++) {
                (void)fprintf(fp, "R-%02d cosine 0.9 a.aicw 4.%d\n", i, i % 10);
            }
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);
    }

    /* 正好 16 条要能通过（上限是能力，不是禁用第 16 条） */
    {
        FILE *fp = fopen(tmp, "wb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            for (i = 0; i < AICAM_RULES_MAX; i++) {
                (void)fprintf(fp, "R-%02d cosine 0.9 a.aicw 4.%d\n", i, i % 10);
            }
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_OK);
        CHECK_EQ_INT(rs.count, AICAM_RULES_MAX);
    }

    /* ROI 字段（A-06）：写法只认 roi=，且必须是真子区域 */
    {
        FILE *fp = fopen(tmp, "wb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            (void)fprintf(fp, "R-r cosine 0.9 a.aicw 4.2.3 roi=0.1,0.1,0.8,0.8\n");
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_OK);
        CHECK_EQ_INT(rs.rules[0].has_roi, 1);
        if (rs.rules[0].has_roi) {
            CHECK(rs.rules[0].roi.x == 0.1 && rs.rules[0].roi.w == 0.8);
        }

        /* 不带 roi 时必须是"整帧"，不能被上一份文件的残值污染 */
        fp = fopen(tmp, "wb");
        if (fp != NULL) {
            (void)fprintf(fp, "R-n cosine 0.9 a.aicw 4.2\n");
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_OK);
        CHECK_EQ_INT(rs.rules[0].has_roi, 0);

        /* 全帧 ROI 拒绝：写了等于没写，留着只会让人以为有 ROI */
        fp = fopen(tmp, "wb");
        if (fp != NULL) {
            (void)fprintf(fp, "R-f cosine 0.9 a.aicw 4.2 roi=0,0,1,1\n");
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

        /* 越界 ROI 拒绝 */
        fp = fopen(tmp, "wb");
        if (fp != NULL) {
            (void)fprintf(fp, "R-x cosine 0.9 a.aicw 4.2 roi=0.5,0.5,0.6,0.4\n");
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

        /* 第六字段写错前缀（如 roi:）也拒绝：只认一种写法 */
        fp = fopen(tmp, "wb");
        if (fp != NULL) {
            (void)fprintf(fp, "R-y cosine 0.9 a.aicw 4.2 roi:0.1,0.1,0.5,0.5\n");
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);

        /* 七个字段：拒绝，不"取前六个" */
        fp = fopen(tmp, "wb");
        if (fp != NULL) {
            (void)fprintf(fp, "R-z cosine 0.9 a.aicw 4.2 roi=0.1,0.1,0.5,0.5 extra\n");
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);
    }

    /* 超长单行（>511 字节）：不截断成半条规则去跑 */
    {
        char pad[600];
        FILE *fp;
        (void)memset(pad, 'a', sizeof pad);
        pad[sizeof pad - 1u] = '\0';
        fp = fopen(tmp, "wb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            (void)fprintf(fp, "R-a cosine 0.9 %s a.aicw 4.1\n", pad);
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_rules_load(&rs, tmp), AICAM_ERR_FORMAT);
    }

    /* NULL 入参 */
    CHECK_EQ_INT(aicam_rules_load(&rs, NULL), AICAM_ERR_ARG);

    (void)remove(tmp);
    CHECK_SUMMARY("test_rules");
}
