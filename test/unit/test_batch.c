/* test/unit/test_batch.c —— 批次清单与百分位的钉子
 *
 * 清单丢一行意味着覆盖率少算一帧，所以这里测的是"坏清单必须整份拒绝"；
 * 百分位测的是"最近秩"是否真的落在真实样本上，而不是插值出的虚构值。
 */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "host/arena.h"
#include "host/batch.h"

static AICAM_ALIGNED(64) unsigned char g_mem[2u * 1024u * 1024u];

static void make_file(const char *path, const char *text)
{
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (fp != NULL) {
        (void)fputs(text, fp);
        (void)fclose(fp);
    }
}

int main(void)
{
    aicam_arena   a;
    aicam_batch   b;
    const char   *tmp = "/tmp/aicam_batch_test.txt";
    double        p50 = 0.0;
    double        p95 = 0.0;
    double        s[32];
    int           i;

    CHECK_EQ_INT(aicam_arena_init(&a, g_mem, sizeof g_mem), AICAM_OK);

    /* 正常清单：注释、空行、行首空白、相对与绝对路径混排 */
    make_file(tmp,
              "# 名单\n"
              "\n"
              "t420.jpg\n"
              "  t444.jpg  \n"
              "/abs/path/tgray.jpg\n");
    CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_OK);
    CHECK_EQ_INT(b.count, 3);
    CHECK(strcmp(b.items[0].path, "/tmp/t420.jpg") == 0);   /* 相对清单所在目录 */
    CHECK(strcmp(b.items[1].path, "/tmp/t444.jpg") == 0);   /* 行尾空白已去掉 */
    CHECK(strcmp(b.items[2].path, "/abs/path/tgray.jpg") == 0);

    /* 空清单不是"零帧复核"，是错 */
    make_file(tmp, "# nothing\n\n");
    CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);

    /* 不存在的清单 */
    CHECK_EQ_INT(aicam_batch_load(&a, &b, "/tmp/definitely-not-here.list"), AICAM_ERR_IO);

    /* 路径超长（>191）：不截断成半个路径去打开 */
    {
        char longname[260];
        char text[300];
        (void)memset(longname, 'a', sizeof longname);
        longname[sizeof longname - 1u] = '\0';
        (void)snprintf(text, sizeof text, "%s.jpg\n", longname);
        make_file(tmp, text);
        CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);
    }

    /* 超过条数上限：不静默丢弃第 4097 帧 */
    {
        FILE *fp = fopen(tmp, "wb");
        int   n;
        CHECK(fp != NULL);
        if (fp != NULL) {
            for (n = 0; n < AICAM_BATCH_MAX + 1; n++) {
                (void)fprintf(fp, "f%05d.jpg\n", n);
            }
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);
    }

    /* 正好上限要能通过 */
    {
        FILE *fp = fopen(tmp, "wb");
        int   n;
        CHECK(fp != NULL);
        if (fp != NULL) {
            for (n = 0; n < AICAM_BATCH_MAX; n++) {
                (void)fprintf(fp, "f%05d.jpg\n", n);
            }
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_OK);
        CHECK_EQ_INT(b.count, AICAM_BATCH_MAX);
    }

    /* 候选后缀：外部检测器给的框写在同一行，路径与框各自独立解析 */
    make_file(tmp,
              "t420.jpg roi=0.250000,0.250000,0.500000,0.500000 id=mid\n"
              "t420.jpg roi=0,0,1,1 id=full\n"
              "with space.jpg\n"
              "t420.jpg roi=0.1,0.2,0.3,0.4\n");
    CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_OK);
    CHECK_EQ_INT(b.count, 4);
    CHECK(strcmp(b.items[0].path, "/tmp/t420.jpg") == 0);   /* 后缀被切掉，不留在路径里 */
    CHECK(strcmp(b.items[0].label, "mid") == 0);
    CHECK(b.items[0].has_roi == 1);
    CHECK(b.items[0].roi.x == 0.25);
    CHECK(b.items[0].roi.w == 0.5);
    CHECK(strcmp(b.items[1].label, "full") == 0);
    CHECK(b.items[1].has_roi == 0);   /* 全帧框等于"没框"，不去多裁一次 */
    CHECK(strcmp(b.items[2].path, "/tmp/with space.jpg") == 0);   /* 空格不属于后缀就还给路径 */
    CHECK(strcmp(b.items[2].label, "") == 0);
    CHECK(b.items[3].label[0] == '\0');   /* 只给框不给 id 也要收 */
    CHECK(b.items[3].has_roi == 1);

    /* 框写含糊 / 认不出的后缀 / 空 id / 超长 id：整份拒绝，不"大概裁一块" */
    make_file(tmp, "t420.jpg roi=0.1,0.2\n");
    CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);
    make_file(tmp, "t420.jpg roi=0.1,0.2,0.3,0.4 extra=1\n");
    CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);
    make_file(tmp, "t420.jpg id=\n");
    CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);
    {
        char text[120];
        char label[48];
        (void)memset(label, 'x', sizeof label - 1u);
        label[sizeof label - 1u] = '\0';
        (void)snprintf(text, sizeof text, "t420.jpg id=%s\n", label);
        make_file(tmp, text);
        CHECK_EQ_INT(aicam_batch_load(&a, &b, tmp), AICAM_ERR_FORMAT);
    }

    /* NULL 入参 */
    CHECK_EQ_INT(aicam_batch_load(&a, NULL, tmp), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_batch_load(&a, &b, NULL), AICAM_ERR_ARG);

    /* 百分位：n=1 时 P50 与 P95 都只能是那一个样本 */
    s[0] = 12.5;
    aicam_batch_percentiles(s, 1, &p50, &p95);
    CHECK(p50 == 12.5);
    CHECK(p95 == 12.5);

    /* n=20，样本 1..20：P50 = 第 10 个（10），P95 = 第 19 个（19） */
    for (i = 0; i < 20; i++) {
        s[i] = (double)(20 - i);   /* 故意给逆序，验证会先排序 */
    }
    aicam_batch_percentiles(s, 20, &p50, &p95);
    CHECK(p50 == 10.0);
    CHECK(p95 == 19.0);

    /* n=100，样本 1..100：P95 = 95，不是 95.05 这种插值 */
    {
        double big[100];
        int    k;
        for (k = 0; k < 100; k++) {
            big[k] = (double)(k + 1);
        }
        aicam_batch_percentiles(big, 100, &p50, &p95);
        CHECK(p50 == 50.0);
        CHECK(p95 == 95.0);
    }

    /* n 非正：输出 0，不读 samples */
    aicam_batch_percentiles(NULL, 0, &p50, &p95);
    CHECK(p50 == 0.0);
    CHECK(p95 == 0.0);

    (void)remove(tmp);
    CHECK_SUMMARY("test_batch");
}
