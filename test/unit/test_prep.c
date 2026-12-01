/* test/unit/test_prep.c —— A-05 验收：缩放与归一化
 *
 * 缩放这部分全部用"能手算"的样本：常数图缩放后仍应是同一常数；2→1 的半像素
 * 中心映射恰好落在中点，权重 0.5/0.5；1→2 放大时两端钳位不得产生渐变。
 * 归一化这部分查平面顺序（CHW 而不是 HWC）和数值口径。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "host/arena.h"
#include "image/resize.h"
#include "image/normalize.h"
#include "harness.h"

int aicam_test_alloc_calls(void);

static unsigned char g_mem[8u * 1024u * 1024u];

static void fill_const(uint8_t *p, int w, int h, int stride, int r, int g, int b)
{
    int y, x;
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            p[(size_t)y * (size_t)stride * 3u + (size_t)x * 3u + 0u] = (uint8_t)r;
            p[(size_t)y * (size_t)stride * 3u + (size_t)x * 3u + 1u] = (uint8_t)g;
            p[(size_t)y * (size_t)stride * 3u + (size_t)x * 3u + 2u] = (uint8_t)b;
        }
    }
}

int main(void)
{
    aicam_arena arena;
    uint8_t    *src;
    uint8_t    *dst;
    float      *chw;
    int         alloc_before;
    int         x, y, c;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_mem, sizeof g_mem), AICAM_OK);

    src = (uint8_t *)aicam_arena_alloc(&arena, 64u * 64u * 3u, 64u);
    dst = (uint8_t *)aicam_arena_alloc(&arena, 32u * 32u * 3u, 64u);
    chw = (float *)aicam_arena_alloc(&arena, 8u * 8u * 3u * sizeof(float), 64u);
    CHECK(src != NULL && dst != NULL && chw != NULL);
    if (src == NULL || dst == NULL || chw == NULL) {
        CHECK_SUMMARY("test_prep");
    }

    /* ---- 参数校验：宽高为 0、stride 小于宽、源目标为空都必须报错 ---- */
    CHECK_EQ_INT(aicam_resize_bilinear(NULL, 8, 8, 8, dst, 4, 4, 4), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_resize_bilinear(src, 8, 8, 8, dst, 0, 4, 4), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_resize_bilinear(src, 8, 8, 8, dst, 4, 4, 3), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_resize_bilinear(src, 8, 8, 7, dst, 4, 4, 4), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_normalize_chw(NULL, 8, 8, &AICAM_NORM_CLIP, chw), AICAM_ERR_ARG);
    {
        aicam_norm bad = { { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 1.0f } };
        CHECK_EQ_INT(aicam_normalize_chw(src, 8, 8, &bad, chw), AICAM_ERR_NUMERIC);
    }

    /* ---- 同尺寸缩放 = 逐字节复制 ---- */
    {
        uint8_t small[8 * 8 * 3];
        uint8_t copy[8 * 8 * 3];
        for (x = 0; x < 8 * 8 * 3; x++) {
            small[x] = (uint8_t)((x * 37 + 11) & 0xFF);
        }
        memcpy(copy, small, sizeof copy);
        CHECK_EQ_INT(aicam_resize_bilinear(small, 8, 8, 8, small, 8, 8, 8), AICAM_OK);
        CHECK(memcmp(small, copy, sizeof copy) == 0);
    }

    /* ---- 常数图缩放到任意尺寸仍是同一常数 ---- */
    fill_const(src, 32, 32, 32, 77, 128, 201);
    CHECK_EQ_INT(aicam_resize_bilinear(src, 32, 32, 32, dst, 17, 13, 17), AICAM_OK);
    {
        int ok = 1;
        for (y = 0; y < 13; y++) {
            for (x = 0; x < 17; x++) {
                const uint8_t *p = dst + (size_t)y * 17u * 3u + (size_t)x * 3u;
                if (p[0] != 77 || p[1] != 128 || p[2] != 201) {
                    ok = 0;
                }
            }
        }
        CHECK(ok);
    }

    /* ---- 2→1 降采样落在两个样本中点 ---- */
    {
        uint8_t two[2 * 3] = { 0, 0, 0, 200, 200, 200 };
        uint8_t one[3] = { 9, 9, 9 };
        CHECK_EQ_INT(aicam_resize_bilinear(two, 2, 1, 2, one, 1, 1, 1), AICAM_OK);
        CHECK_EQ_INT(one[0], 100);
        CHECK_EQ_INT(one[1], 100);
        CHECK_EQ_INT(one[2], 100);
    }

    /* ---- 8→3 降采样：采样点钳位后不得越界，且输出必须是源值的凸组合 ---- */
    {
        uint8_t ramp[8 * 3];
        uint8_t out3[3 * 3];
        for (x = 0; x < 8; x++) {
            ramp[x * 3 + 0] = (uint8_t)(x * 30);
            ramp[x * 3 + 1] = (uint8_t)(x * 30);
            ramp[x * 3 + 2] = (uint8_t)(x * 30);
        }
        CHECK_EQ_INT(aicam_resize_bilinear(ramp, 8, 1, 8, out3, 3, 1, 3), AICAM_OK);
        for (x = 0; x < 3; x++) {
            int v = out3[x * 3];
            CHECK(v >= 0 && v <= 210);
        }
        /* 单调输入必须给出单调输出，否则说明采样点算错 */
        CHECK(out3[0] <= out3[3] && out3[3] <= out3[6]);
    }

    /* ---- 1→4 放大：单点图放大后处处同值 ---- */
    {
        uint8_t dot[3] = { 12, 34, 56 };
        uint8_t big[4 * 4 * 3];
        CHECK_EQ_INT(aicam_resize_bilinear(dot, 1, 1, 1, big, 4, 4, 4), AICAM_OK);
        for (x = 0; x < 16; x++) {
            CHECK_EQ_INT(big[x * 3 + 0], 12);
            CHECK_EQ_INT(big[x * 3 + 1], 34);
            CHECK_EQ_INT(big[x * 3 + 2], 56);
        }
    }

    /* ---- 归一化：CHW 平面顺序与数值口径 ---- */
    {
        uint8_t px[3] = { 255, 0, 0 };
        aicam_norm unit = { { 0.5f, 0.5f, 0.5f }, { 0.5f, 0.5f, 0.5f } };
        CHECK_EQ_INT(aicam_normalize_chw(px, 1, 1, &unit, chw), AICAM_OK);
        CHECK(fabsf(chw[0] - 1.0f) < 1e-6f);  /* R: 1.0/0.5 = 1.0 */
        CHECK(fabsf(chw[1] + 1.0f) < 1e-6f);  /* G: -0.5/0.5 = -1.0 */
        CHECK(fabsf(chw[2] + 1.0f) < 1e-6f);
    }
    {
        /* 2x2 棋盘：确认下标是 c*H*W + y*W + x，而不是按像素交织 */
        uint8_t q[12] = {
            255, 0, 0, 0, 255, 0,
            0, 0, 255, 255, 255, 255
        };
        aicam_norm unit = { { 0.5f, 0.5f, 0.5f }, { 0.5f, 0.5f, 0.5f } };
        CHECK_EQ_INT(aicam_normalize_chw(q, 2, 2, &unit, chw), AICAM_OK);
        CHECK(fabsf(chw[0] - 1.0f) < 1e-6f);   /* R(p0) */
        CHECK(fabsf(chw[1] + 1.0f) < 1e-6f);   /* R(p1) */
        CHECK(fabsf(chw[4] + 1.0f) < 1e-6f);   /* G(p0) */
        CHECK(fabsf(chw[5] - 1.0f) < 1e-6f);   /* G(p1) */
        CHECK(fabsf(chw[10] - 1.0f) < 1e-6f);  /* B(p2) */
        CHECK(fabsf(chw[11] - 1.0f) < 1e-6f);  /* B(p3) */
    }

    /* ---- 缩放 + 归一化全程零动态分配 ---- */
    {
        uint8_t *s2 = (uint8_t *)aicam_arena_alloc(&arena, 48u * 48u * 3u, 64u);
        uint8_t *d2 = (uint8_t *)aicam_arena_alloc(&arena, 8u * 8u * 3u, 64u);
        CHECK(s2 != NULL && d2 != NULL);
        if (s2 != NULL && d2 != NULL) {
            fill_const(s2, 48, 48, 48, 1, 2, 3);
            alloc_before = aicam_test_alloc_calls();
            CHECK_EQ_INT(aicam_resize_bilinear(s2, 48, 48, 48, d2, 8, 8, 8), AICAM_OK);
            CHECK_EQ_INT(aicam_normalize_chw(d2, 8, 8, &AICAM_NORM_CLIP, chw), AICAM_OK);
            CHECK_EQ_INT(aicam_test_alloc_calls(), alloc_before);
        }
    }

    /* ---- CLIP 口径的均值不为 0，确认真的参与了计算 ---- */
    {
        uint8_t px[3] = { 255, 255, 255 };
        CHECK_EQ_INT(aicam_normalize_chw(px, 1, 1, &AICAM_NORM_CLIP, chw), AICAM_OK);
        for (c = 0; c < 3; c++) {
            CHECK(chw[c] > 1.0f && chw[c] < 2.5f);
        }
    }

    CHECK_SUMMARY("test_prep");
}
