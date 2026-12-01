/* test/unit/test_gemm_avx2.c —— A-09 验收：AVX2 GEMM 与参考实现逐位相同
 *
 * 这里不设容差：AVX2 版只把 j 方向向量化，每个输出元素仍按 k 升序单累加器，
 * 与参考实现同序，所以结果必须逐位相同。要求 memcmp 相等，是比"差小于 1e-5"
 * 更强的判据，也是复核链路能接受的做法——两条路径不能给出两个不同答案。
 *
 * 形状覆盖：N 是 8 的倍数 / 不是；K 很小 / 很深（>1000，验单累加器不漂）；
 * M=1 的退化成矩阵向量乘。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/arena.h"
#include "host/clock.h"
#include "host/cpu.h"
#include "kernel/gemm.h"
#include "harness.h"

static unsigned char g_mem[16u * 1024u * 1024u];

/* 固定种子的 LCG：不依赖 libc 的 rand 实现，样本在任何机器上一致 */
static uint32_t g_seed = 20261129u;

static float next_val(void)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (float)((int)((g_seed >> 8) & 0xFFFFu) - 32768) / 4096.0f;
}

static int check_case(aicam_arena *a, int M, int K, int N, const char *label)
{
    float *A = (float *)aicam_arena_alloc(a, (size_t)M * (size_t)K * sizeof(float), 64u);
    float *B = (float *)aicam_arena_alloc(a, (size_t)K * (size_t)N * sizeof(float), 64u);
    float *C1 = (float *)aicam_arena_alloc(a, (size_t)M * (size_t)N * sizeof(float), 64u);
    float *C2 = (float *)aicam_arena_alloc(a, (size_t)M * (size_t)N * sizeof(float), 64u);
    int    i;
    int    same;
    aicam_cpu_info cpu;

    if (A == NULL || B == NULL || C1 == NULL || C2 == NULL) {
        fprintf(stderr, "[%s] 竞技场不足\n", label);
        return 0;
    }
    for (i = 0; i < M * K; i++) {
        A[i] = next_val();
    }
    for (i = 0; i < K * N; i++) {
        B[i] = next_val();
    }

    CHECK_EQ_INT(aicam_gemm_f32(A, M, K, B, N, C1), AICAM_OK);

    aicam_cpu_probe(&cpu);
    if (!cpu.has_avx2) {
        fprintf(stderr, "[%s] 本机无 AVX2，跳过对拍\n", label);
        return 1;
    }
    CHECK_EQ_INT(aicam_gemm_f32_avx2(A, M, K, B, N, C2), AICAM_OK);
    same = (memcmp(C1, C2, (size_t)M * (size_t)N * sizeof(float)) == 0);
    CHECK(same);
    if (!same) {
        for (i = 0; i < M * N; i++) {
            if (C1[i] != C2[i]) {
                fprintf(stderr, "[%s] 首个不一致 idx=%d ref=%.9g avx2=%.9g\n",
                        label, i, (double)C1[i], (double)C2[i]);
                break;
            }
        }
    }
    fprintf(stderr, "[%s] %dx%d × %dx%d 逐位一致=%d\n", label, M, K, K, N, same);
    return 1;
}

int main(void)
{
    aicam_arena   arena;
    const char   *kernel = NULL;
    aicam_status  st;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_mem, sizeof g_mem), AICAM_OK);

    (void)check_case(&arena, 2, 3, 2, "手算小例");
    (void)check_case(&arena, 5, 7, 8, "N=8");
    (void)check_case(&arena, 5, 7, 9, "N=9 带尾巴");
    (void)check_case(&arena, 1, 6, 13, "行向量×矩阵");
    (void)check_case(&arena, 17, 1301, 24, "深 K");

    /* 选路：有 AVX2 就必须选 avx2，没有就明确叫 ref，不能含糊 */
    {
        int    dims = 64;
        float *A = (float *)aicam_arena_alloc(&arena, (size_t)dims * (size_t)dims * sizeof(float), 64u);
        float *B = (float *)aicam_arena_alloc(&arena, (size_t)dims * (size_t)dims * sizeof(float), 64u);
        float *C = (float *)aicam_arena_alloc(&arena, (size_t)dims * (size_t)dims * sizeof(float), 64u);
        int    i;
        aicam_cpu_info cpu;

        CHECK(A != NULL && B != NULL && C != NULL);
        if (A != NULL && B != NULL && C != NULL) {
            for (i = 0; i < dims * dims; i++) {
                A[i] = (float)(i % 17) * 0.25f;
                B[i] = (float)(i % 13) * 0.5f;
            }
            st = aicam_gemm_f32_auto(A, dims, dims, B, dims, C, &kernel);
            CHECK_EQ_INT(st, AICAM_OK);
            CHECK(kernel != NULL);
            aicam_cpu_probe(&cpu);
            if (cpu.has_avx2) {
                CHECK(kernel != NULL && strcmp(kernel, "gemm.avx2") == 0);
            } else {
                CHECK(kernel != NULL && strcmp(kernel, "gemm.ref") == 0);
            }
            fprintf(stderr, "[auto] kernel=%s\n", kernel != NULL ? kernel : "(null)");
        }
    }

    /* 参数校验：AVX2 版与参考版报同样的错 */
    CHECK_EQ_INT(aicam_gemm_f32_avx2(NULL, 4, 4, NULL, 4, NULL), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_gemm_f32_auto(NULL, 0, 0, NULL, 0, NULL, NULL), AICAM_ERR_ARG);

    /* 计时只做参考打印，不设门槛：机器不同，门槛只能当噪声 */
    {
        int    n = 256;
        float *A = (float *)aicam_arena_alloc(&arena, (size_t)n * (size_t)n * sizeof(float), 64u);
        float *B = (float *)aicam_arena_alloc(&arena, (size_t)n * (size_t)n * sizeof(float), 64u);
        float *C = (float *)aicam_arena_alloc(&arena, (size_t)n * (size_t)n * sizeof(float), 64u);
        int    i;

        if (A != NULL && B != NULL && C != NULL) {
            for (i = 0; i < n * n; i++) {
                A[i] = (float)(i % 9) * 0.125f;
                B[i] = (float)(i % 7) * 0.25f;
            }
            {
                aicam_ns t0 = aicam_now_ns();
                aicam_ns t1;
                aicam_ns t2;
                double   ms_ref;
                double   ms_avx2;
                (void)aicam_gemm_f32(A, n, n, B, n, C);
                t1 = aicam_now_ns();
                (void)aicam_gemm_f32_avx2(A, n, n, B, n, C);
                t2 = aicam_now_ns();
                ms_ref = aicam_ns_to_ms(t1 - t0);
                ms_avx2 = aicam_ns_to_ms(t2 - t1);
                fprintf(stderr, "[256x256x256] ref=%.3f ms avx2=%.3f ms 加速=%.2fx\n",
                        ms_ref, ms_avx2, ms_avx2 > 0.0 ? ms_ref / ms_avx2 : 0.0);
            }
        }
    }

    CHECK_SUMMARY("test_gemm_avx2");
}
