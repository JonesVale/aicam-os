/* test/unit/test_jpeg.c —— A-04 验收测试
 *
 * 判据：与 libjpeg 的参考解码逐像素最大差 ≤2，平均差 <0.5。
 * 参考由 cjpeg/djpeg（-nosmooth，即最近邻上采样）生成，仅作测试对照，
 * 不进生产代码——生产实现必须自己掌握舍入规则。
 *
 * 覆盖：4:2:0、4:4:4、灰度三种采样，含尺寸不是 8 或 16 整数倍的边界样本。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/arena.h"
#include "image/jpeg.h"
#include "ingest/reader.h"
#include "harness.h"

static unsigned char g_arena_mem[32u * 1024u * 1024u];

static int load_ppm(const char *path, unsigned char *out, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    char  magic[3] = {0};
    int   maxval = 0;
    int   c;

    if (f == NULL) {
        return -1;
    }
    if (fscanf(f, "%2s", magic) != 1 || strcmp(magic, "P6") != 0) {
        fclose(f);
        return -1;
    }
    if (fscanf(f, "%d %d %d", w, h, &maxval) != 3 || maxval != 255) {
        fclose(f);
        return -1;
    }
    c = fgetc(f); /* 跳过头部最后一个换行 */
    (void)c;
    if (fread(out, 3u, (size_t)(*w) * (size_t)(*h), f) != (size_t)(*w) * (size_t)(*h)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

static void run_case(aicam_arena *arena, const char *jpg_path, const char *ppm_path, const char *label)
{
    uint8_t       *raw = NULL;
    size_t         raw_len = 0;
    uint8_t       *rgb = NULL;
    int            w = 0;
    int            h = 0;
    unsigned char *ref;
    int            rw = 0;
    int            rh = 0;
    int            maxdiff = 0;
    double         sumdiff = 0.0;
    size_t         i;
    size_t         n;

    CHECK_EQ_INT(aicam_read_file_arena(arena, jpg_path, &raw, &raw_len), AICAM_OK);
    if (raw == NULL) {
        fprintf(stderr, "[%s] 读取失败\n", label);
        return;
    }
    CHECK_EQ_INT(aicam_jpeg_decode_rgb(arena, raw, raw_len, &rgb, &w, &h), AICAM_OK);
    if (rgb == NULL) {
        fprintf(stderr, "[%s] 解码失败\n", label);
        return;
    }

    ref = (unsigned char *)malloc(4096u * 4096u * 3u);
    if (load_ppm(ppm_path, ref, &rw, &rh) != 0) {
        fprintf(stderr, "[%s] 参考图读取失败\n", label);
        free(ref);
        return;
    }

    CHECK_EQ_INT(w, rw);
    CHECK_EQ_INT(h, rh);
    if (w == rw && h == rh) {
        n = (size_t)w * (size_t)h * 3u;
        for (i = 0; i < n; i++) {
            int d = (int)rgb[i] - (int)ref[i];
            if (d < 0) {
                d = -d;
            }
            if (d > maxdiff) {
                maxdiff = d;
            }
            sumdiff += (double)d;
        }
        fprintf(stderr, "[%s] %dx%d  max=%d  mean=%.2f\n", label, w, h, maxdiff, sumdiff / (double)n);
        CHECK(maxdiff <= 2);
        CHECK((sumdiff / (double)n) < 0.5);
    }
    free(ref);
}

int main(void)
{
    aicam_arena arena;
    aicam_jpeg_info info;
    uint8_t  *raw = NULL;
    size_t    len = 0;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_arena_mem, sizeof g_arena_mem), AICAM_OK);

    /* 头部解析 */
    CHECK_EQ_INT(aicam_read_file_arena(&arena, "test/data/t420.jpg", &raw, &len), AICAM_OK);
    CHECK_EQ_INT(aicam_jpeg_info_parse(raw, len, &info), AICAM_OK);
    CHECK_EQ_INT(info.width, 64);
    CHECK_EQ_INT(info.height, 48);
    CHECK_EQ_INT(info.components, 3);

    /* 非 JPEG 输入必须被拒绝，而不是解出垃圾 */
    {
        uint8_t junk[16] = { 0xFF, 0xD8, 0x00, 0x01 };
        uint8_t *out = NULL;
        int      w = 0;
        int      h = 0;
        CHECK(aicam_jpeg_decode_rgb(&arena, junk, sizeof junk, &out, &w, &h) != AICAM_OK);
    }

    run_case(&arena, "test/data/t420.jpg", "test/data/t420.ppm", "4:2:0");
    run_case(&arena, "test/data/t444.jpg", "test/data/t444.ppm", "4:4:4");
    run_case(&arena, "test/data/tgray.jpg", "test/data/tgray.ppm", "gray");
    run_case(&arena, "test/data/todd.jpg", "test/data/todd.ppm", "odd-size");

    CHECK_SUMMARY("test_jpeg");
}
