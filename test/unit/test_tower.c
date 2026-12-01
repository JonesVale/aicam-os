/* test/unit/test_tower.c —— A-08 第一段验收：权重容器、参考 GEMM、patch embed
 *
 * 三块都用能手算的数值验：
 * - GEMM 用 2×3 乘 3×2，结果 4 个数全部写死；
 * - patch embed 用"指示权重"（只取某一个像素），这样输出必须精确等于图上某个像素，
 *   任何下标错位（通道、dy/dx、patch 顺序）都会立刻暴露；
 * - 权重容器查形状与字节数自洽、offset 越界、名字缺失、形状不符四类错误。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "host/arena.h"
#include "kernel/gemm.h"
#include "kernel/patch_embed.h"
#include "kernel/weights.h"
#include "harness.h"

static unsigned char g_mem[8u * 1024u * 1024u];

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_u32(p + 4, (uint32_t)(v >> 32));
}

/* 容器布局：16 字节头 + count×72 字节目录 + 64 字节对齐后接 payload */
#define DIR_BYTES 72u

static size_t entry_at(size_t i)
{
    return 16u + i * DIR_BYTES;
}

static void write_entry(uint8_t *buf, size_t i, const char *name, aicam_dtype dt,
                        int ndim, const int *dim, uint64_t offset, uint64_t bytes)
{
    uint8_t *p = buf + entry_at(i);
    size_t   n = strlen(name);
    int      d;

    memset(p, 0, DIR_BYTES);
    memcpy(p, name, n < AICAM_W_NAME ? n : AICAM_W_NAME);
    put_u32(p + 32u, (uint32_t)dt);
    put_u32(p + 36u, (uint32_t)ndim);
    for (d = 0; d < 4; d++) {
        put_u32(p + 40u + (size_t)d * 4u, (uint32_t)((d < ndim) ? dim[d] : 0));
    }
    put_u64(p + 56u, offset);
    put_u64(p + 64u, bytes);
}

int main(void)
{
    aicam_arena  arena;
    uint8_t     *buf;
    size_t       payload;
    aicam_weights wts;
    aicam_tensor  t;
    int           dims_w[2] = { 2, 12 };
    int           dims_b[1] = { 2 };
    int           dims_alt[2] = { 1, 4 };
    float        *pw;
    float        *pb;
    float        *palt;
    int           i;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_mem, sizeof g_mem), AICAM_OK);

    buf = (uint8_t *)aicam_arena_alloc(&arena, 4096u, 64u);
    CHECK(buf != NULL);
    if (buf == NULL) {
        CHECK_SUMMARY("test_tower");
    }
    memset(buf, 0, 4096u);
    payload = (entry_at(3u) + 63u) & ~(size_t)63u;

    put_u32(buf + 0u, AICAM_W_MAGIC);
    put_u32(buf + 4u, AICAM_W_VERSION);
    put_u32(buf + 8u, 3u);

    /* embed.w: f32 [2,12] = 96 字节；embed.b: f32 [2]；alt.w: f16 [1,4] */
    write_entry(buf, 0u, "embed.w", AICAM_DT_F32, 2, dims_w, 0u, 2u * 12u * 4u);
    write_entry(buf, 1u, "embed.b", AICAM_DT_F32, 1, dims_b, 96u, 2u * 4u);
    write_entry(buf, 2u, "alt.w", AICAM_DT_F16, 2, dims_alt, 104u, 4u * 2u);

    pw = (float *)(void *)(buf + payload);
    pb = (float *)(void *)(buf + payload + 96u);
    palt = (float *)(void *)(buf + payload + 104u); /* 仅测试里当 f16 位模式容器用 */
    for (i = 0; i < 24; i++) {
        pw[i] = (float)i * 0.5f;
    }
    pb[0] = 0.5f;
    pb[1] = -0.25f;
    palt[0] = 1.0f;
    palt[1] = 2.0f;
    palt[2] = 3.0f;
    palt[3] = 4.0f;

    /* ---- 容器：正常加载与绑定 ---- */
    CHECK_EQ_INT(aicam_weights_load(&arena, buf, payload + 112u, &wts), AICAM_OK);
    CHECK_EQ_INT(aicam_weights_count(&wts), 3);
    CHECK(strcmp(aicam_weights_name(&wts, 0), "embed.w") == 0);
    CHECK(strcmp(aicam_weights_name(&wts, 2), "alt.w") == 0);
    CHECK(aicam_weights_name(&wts, 3) == NULL);

    CHECK_EQ_INT(aicam_weights_bind(&wts, "embed.w", AICAM_DT_F32, 2, dims_w, &t), AICAM_OK);
    CHECK_EQ_INT(t.count, 24);
    CHECK(fabsf(aicam_tensor_get_f32(&t, 0u) - 0.0f) < 1e-6f);
    CHECK(fabsf(aicam_tensor_get_f32(&t, 23u) - 11.5f) < 1e-6f);

    /* 视图共享内存：改源数据，绑定处必须看得见（否则就是偷偷复制了） */
    pw[5] = 42.0f;
    CHECK(fabsf(aicam_tensor_get_f32(&t, 5u) - 42.0f) < 1e-6f);
    pw[5] = 2.5f;

    /* ---- 容器：四类错误必须被拒 ---- */
    {
        int bad_dims[2] = { 2, 13 };
        CHECK_EQ_INT(aicam_weights_bind(&wts, "embed.w", AICAM_DT_F32, 2, bad_dims, &t), AICAM_ERR_FORMAT);
        CHECK_EQ_INT(aicam_weights_bind(&wts, "embed.w", AICAM_DT_F16, 2, dims_w, &t), AICAM_ERR_FORMAT);
        CHECK_EQ_INT(aicam_weights_bind(&wts, "no.such", AICAM_DT_F32, 2, dims_w, &t), AICAM_ERR_STATE);
    }
    {
        aicam_weights bad;
        aicam_arena  scratch;
        uint8_t     *copy;

        /* 魔数错 */
        CHECK_EQ_INT(aicam_arena_init(&scratch, g_mem + (2u << 20), 1u << 20), AICAM_OK);
        copy = (uint8_t *)aicam_arena_alloc(&scratch, 4096u, 64u);
        CHECK(copy != NULL);
        memcpy(copy, buf, payload + 112u);
        put_u32(copy + 0u, 0xDEADBEEFu);
        CHECK_EQ_INT(aicam_weights_load(&scratch, copy, payload + 112u, &bad), AICAM_ERR_FORMAT);

        /* 版本不支持 */
        memcpy(copy, buf, payload + 112u);
        put_u32(copy + 4u, 9u);
        CHECK_EQ_INT(aicam_weights_load(&scratch, copy, payload + 112u, &bad), AICAM_ERR_UNSUPPORTED);

        /* 字节数与形状不自洽 */
        memcpy(copy, buf, payload + 112u);
        put_u64(copy + entry_at(0u) + 64u, 95u);
        CHECK_EQ_INT(aicam_weights_load(&scratch, copy, payload + 112u, &bad), AICAM_ERR_FORMAT);

        /* offset 越界 */
        memcpy(copy, buf, payload + 112u);
        put_u64(copy + entry_at(2u) + 56u, 1ull << 20);
        CHECK_EQ_INT(aicam_weights_load(&scratch, copy, payload + 112u, &bad), AICAM_ERR_FORMAT);

        /* 文件被截断 */
        CHECK_EQ_INT(aicam_weights_load(&scratch, copy, 100u, &bad), AICAM_ERR_FORMAT);
    }

    /* ---- GEMM：2×3 乘 3×2，四个数手算 ---- */
    {
        float A[6] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f };
        float B[6] = { 7.0f, 8.0f, 9.0f, 10.0f, 11.0f, 12.0f };
        float C[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        CHECK_EQ_INT(aicam_gemm_f32(A, 2, 3, B, 2, C), AICAM_OK);
        CHECK(fabsf(C[0] - 58.0f) < 1e-5f);   /* 1*7+2*9+3*11 */
        CHECK(fabsf(C[1] - 64.0f) < 1e-5f);   /* 1*8+2*10+3*12 */
        CHECK(fabsf(C[2] - 139.0f) < 1e-5f);  /* 4*7+5*9+6*11 */
        CHECK(fabsf(C[3] - 154.0f) < 1e-5f);  /* 4*8+5*10+6*12 */
        CHECK_EQ_INT(aicam_gemm_f32(NULL, 2, 3, B, 2, C), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_gemm_f32(A, 2, 0, B, 2, C), AICAM_ERR_ARG);
    }

    /* ---- patch embed：指示权重，输出必须等于指定像素 ---- */
    {
        float img[3 * 4 * 4];
        float out[2 * 2 * 2];
        int   wd[2] = { 2, 12 };
        int   c;
        int   y;
        int   x;
        float bias[2] = { 0.5f, 0.0f };
        aicam_tensor wi;

        for (c = 0; c < 3; c++) {
            for (y = 0; y < 4; y++) {
                for (x = 0; x < 4; x++) {
                    img[c * 16 + y * 4 + x] = (float)(c * 100 + y * 4 + x);
                }
            }
        }

        /* wi 直接从容器绑，payload 只放 24 个权重 */
        CHECK_EQ_INT(aicam_weights_bind(&wts, "embed.w", AICAM_DT_F32, 2, wd, &wi), AICAM_OK);
        for (i = 0; i < 24; i++) {
            pw[i] = 0.0f;
        }
        pw[0] = 1.0f;   /* d=0 取 c0, dy0, dx0 */
        pw[12 + 7] = 1.0f; /* d=1 取 c1, dy1, dx1 */

        CHECK_EQ_INT(aicam_patch_embed(img, 4, 4, 2, &wi, NULL, out), AICAM_OK);
        CHECK(fabsf(out[0] - 0.0f) < 1e-6f);   /* patch(0,0) → (0,0) */
        CHECK(fabsf(out[1] - 2.0f) < 1e-6f);   /* patch(0,1) → (0,2) */
        CHECK(fabsf(out[2] - 8.0f) < 1e-6f);   /* patch(1,0) → (2,0) */
        CHECK(fabsf(out[3] - 10.0f) < 1e-6f);  /* patch(1,1) → (2,2) */
        CHECK(fabsf(out[4] - 105.0f) < 1e-6f); /* c1, (1,1) */
        CHECK(fabsf(out[5] - 107.0f) < 1e-6f); /* c1, (1,3) */
        CHECK(fabsf(out[6] - 113.0f) < 1e-6f); /* c1, (3,1) */
        CHECK(fabsf(out[7] - 115.0f) < 1e-6f); /* c1, (3,3) */

        /* 偏置必须真的加上去 */
        CHECK_EQ_INT(aicam_patch_embed(img, 4, 4, 2, &wi, bias, out), AICAM_OK);
        CHECK(fabsf(out[0] - 0.5f) < 1e-6f);
        CHECK(fabsf(out[4] - 105.0f) < 1e-6f); /* d=1 的偏置为 0 */

        /* 尺寸不整、形状不符、空指针 */
        CHECK_EQ_INT(aicam_patch_embed(img, 5, 4, 2, &wi, NULL, out), AICAM_ERR_ARG);
        {
            int bad[2] = { 2, 10 };
            aicam_tensor bw;
            bw.dt = AICAM_DT_F32;
            bw.ndim = 2;
            bw.dim[0] = bad[0];
            bw.dim[1] = bad[1];
            bw.dim[2] = 0;
            bw.dim[3] = 0;
            bw.count = 20u;
            bw.data = pw;
            CHECK_EQ_INT(aicam_patch_embed(img, 4, 4, 2, &bw, NULL, out), AICAM_ERR_ARG);
        }
        CHECK_EQ_INT(aicam_patch_embed(NULL, 4, 4, 2, &wi, NULL, out), AICAM_ERR_ARG);
    }

    CHECK_SUMMARY("test_tower");
}
