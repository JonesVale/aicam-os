/* test/unit/test_kernel.c —— A-08 前置验收：f16 转换与张量容器
 *
 * f16 这部分用规范里的确定值查（不是查"差不多"）：1.0=-0x3C00、65504=0x7BFF、
 * 2^-14=0x0400、2^-24=0x0001。再有几条边界：上溢必须变 Inf 而不是钳到最大值，
 * NaN 不得被伪装成 Inf（这一条错了，后面"非有限值检测"就形同虚设）。
 *
 * 张量这部分查三件事：布局连续性、f16/f32 同值同校验和、统计值手算得出来。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "host/arena.h"
#include "kernel/f16.h"
#include "kernel/tensor.h"
#include "harness.h"

static unsigned char g_mem[8u * 1024u * 1024u];

static float bits_to_f32(uint32_t b)
{
    float f;
    memcpy(&f, &b, sizeof f);
    return f;
}

int main(void)
{
    aicam_arena arena;
    aicam_tensor tf32;
    aicam_tensor tf16;
    int          dims[3] = { 2, 2, 2 };
    float        vals[8] = { 0.5f, 1.5f, -2.5f, 8.0f, 0.25f, -0.75f, 4.0f, 16.0f };
    uint64_t     h1;
    uint64_t     h2;
    size_t       i;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_mem, sizeof g_mem), AICAM_OK);

    /* ---- f32 → f16：规范确定值 ---- */
    CHECK_EQ_INT(aicam_f32_to_f16(1.0f), 0x3C00);
    CHECK_EQ_INT(aicam_f32_to_f16(-2.0f), 0xC000);
    CHECK_EQ_INT(aicam_f32_to_f16(0.0f), 0x0000);
    CHECK_EQ_INT(aicam_f32_to_f16(-0.0f), 0x8000);
    CHECK_EQ_INT(aicam_f32_to_f16(65504.0f), 0x7BFF);     /* f16 最大有限值 */
    CHECK_EQ_INT(aicam_f32_to_f16(6.1035156e-5f), 0x0400); /* 2^-14，最小正规数 */
    CHECK_EQ_INT(aicam_f32_to_f16(5.9604645e-8f), 0x0001); /* 2^-24，最小次正规数 */
    CHECK_EQ_INT(aicam_f32_to_f16(0.1f), 0x2E66);          /* 0.1 的最近邻 */

    /* 上溢：不能钳到 0x7BFF，必须是 Inf */
    CHECK_EQ_INT(aicam_f32_to_f16(70000.0f), 0x7C00);
    CHECK_EQ_INT(aicam_f32_to_f16(-70000.0f), 0xFC00);

    /* Inf / NaN */
    CHECK_EQ_INT(aicam_f32_to_f16(bits_to_f32(0x7F800000u)), 0x7C00);
    {
        uint16_t h = aicam_f32_to_f16(bits_to_f32(0x7FC00000u));
        CHECK((h & 0x7C00u) == 0x7C00u);
        CHECK((h & 0x03FFu) != 0u); /* 尾数非零 → 仍是 NaN */
    }

    /* 舍入到偶：2^-25 恰好是半个最小次正规，应向偶数取整 → 0 */
    CHECK_EQ_INT(aicam_f32_to_f16(bits_to_f32(0x33000000u)), 0x0000);
    /* 略大于半个 → 进位到 1 */
    CHECK_EQ_INT(aicam_f32_to_f16(bits_to_f32(0x33000001u)), 0x0001);

    /* ---- f16 → f32：无损展开与往返误差界 ---- */
    CHECK(fabsf(aicam_f16_to_f32(0x3C00) - 1.0f) < 1e-9f);
    CHECK(fabsf(aicam_f16_to_f32(0x0400) - 6.1035156e-5f) < 1e-12f);
    CHECK(fabsf(aicam_f16_to_f32(0x0001) - 5.9604645e-8f) < 1e-12f);
    CHECK(isinf(aicam_f16_to_f32(0x7C00)));
    CHECK(isnan(aicam_f16_to_f32(0x7E00)));
    {
        int bad = 0;
        for (i = 0; i < 2048u; i++) {
            float v = (float)((int)i - 1024) * 0.37f;
            float back = aicam_f16_to_f32(aicam_f32_to_f16(v));
            float err = fabsf(back - v);
            float lim = fmaxf(fabsf(v) * (1.0f / 1024.0f), 6e-8f);
            if (err > lim) {
                bad++;
            }
        }
        CHECK_EQ_INT(bad, 0);
    }

    /* ---- 张量：布局、写入、读取 ---- */
    CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F32, 3, dims, &tf32), AICAM_OK);
    CHECK_EQ_INT(tf32.count, 8);
    CHECK_EQ_INT(tf32.dim[0], 2);
    CHECK_EQ_INT(tf32.dim[1], 2);
    CHECK_EQ_INT(tf32.dim[2], 2);
    CHECK_EQ_INT(aicam_tensor_fill_f32(&tf32, vals, 8), AICAM_OK);
    CHECK(fabsf(aicam_tensor_get_f32(&tf32, 3u) - 8.0f) < 1e-6f);
    CHECK(fabsf(aicam_tensor_get_f32(&tf32, 7u) - 16.0f) < 1e-6f);

    /* 元素数与张量不匹配必须报错，不允许"写一半" */
    CHECK_EQ_INT(aicam_tensor_fill_f32(&tf32, vals, 7), AICAM_ERR_ARG);
    /* 越界读返回 NaN，而不是越界访问内存 */
    CHECK(isnan(aicam_tensor_get_f32(&tf32, 8u)));

    /* ---- 校验和：同一批数值，f16 与 f32 同值 ---- */
    CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F16, 3, dims, &tf16), AICAM_OK);
    CHECK_EQ_INT(aicam_tensor_fill_f32(&tf16, vals, 8), AICAM_OK);
    h1 = aicam_tensor_checksum(&tf32);
    h2 = aicam_tensor_checksum(&tf16);
    CHECK(h1 == h2);
    CHECK(h1 != 0u);

    /* 校验和要能抓到单点改动 */
    {
        float *p = (float *)tf32.data;
        p[2] = -2.5000005f;
        CHECK(aicam_tensor_checksum(&tf32) != h1);
        p[2] = -2.5f;
        CHECK_EQ_INT((long long)aicam_tensor_checksum(&tf32), (long long)h1);
    }

    /* ---- 统计：min/max/mean 能手算 ---- */
    {
        float lo = 0.0f;
        float hi = 0.0f;
        double mean = 0.0;
        CHECK_EQ_INT(aicam_tensor_stats(&tf32, &lo, &hi, &mean), AICAM_OK);
        CHECK(fabsf(lo + 2.5f) < 1e-6f);
        CHECK(fabsf(hi - 16.0f) < 1e-6f);
        /* (0.5+1.5-2.5+8+0.25-0.75+4+16)/8 = 27/8 = 3.375 */
        CHECK(fabs(mean - 3.375) < 1e-9);
    }

    /* ---- 竞技场不足时明确报 NOMEM，不切半块 ---- */
    {
        aicam_tensor big;
        int          bd[2] = { 4096, 4096 };
        CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F32, 2, bd, &big), AICAM_ERR_NOMEM);
    }

    /* ---- 参数校验 ---- */
    {
        aicam_tensor t;
        int          bad_dims[2] = { 0, 4 };
        CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F32, 0, dims, &t), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F32, 2, bad_dims, &t), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_tensor_stats(NULL, NULL, NULL, NULL), AICAM_ERR_ARG);
    }

    CHECK_SUMMARY("test_kernel");
}
