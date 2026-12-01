/* kernel/gemm.c —— 参考矩阵乘 + AVX2（A-08 / A-09） */
#include "kernel/gemm.h"

#if defined(__AVX2__)
#  include <immintrin.h>
#endif

#include "host/cpu.h"

aicam_status aicam_gemm_f32(const float *A, int M, int K,
                            const float *B, int N, float *C)
{
    int i;
    int j;
    int k;

    if (A == NULL || B == NULL || C == NULL) {
        return AICAM_ERR_ARG;
    }
    if (M <= 0 || K <= 0 || N <= 0) {
        return AICAM_ERR_ARG;
    }

    for (i = 0; i < M; i++) {
        for (j = 0; j < N; j++) {
            float acc = 0.0f;
            for (k = 0; k < K; k++) {
                acc += A[(size_t)i * (size_t)K + (size_t)k] * B[(size_t)k * (size_t)N + (size_t)j];
            }
            C[(size_t)i * (size_t)N + (size_t)j] = acc;
        }
    }
    return AICAM_OK;
}

aicam_status aicam_gemm_f32_avx2(const float *A, int M, int K,
                                 const float *B, int N, float *C)
{
    if (A == NULL || B == NULL || C == NULL) {
        return AICAM_ERR_ARG;
    }
    if (M <= 0 || K <= 0 || N <= 0) {
        return AICAM_ERR_ARG;
    }

#if defined(__AVX2__)
    {
        int i;
        int k;
        int j;

        for (i = 0; i < M; i++) {
            const float *arow = A + (size_t)i * (size_t)K;
            float       *crow = C + (size_t)i * (size_t)N;
            int          nvec = N & ~7;

            for (j = 0; j < nvec; j += 8) {
                __m256 acc = _mm256_setzero_ps();
                for (k = 0; k < K; k++) {
                    __m256 a = _mm256_broadcast_ss(arow + k);
                    __m256 b = _mm256_loadu_ps(B + (size_t)k * (size_t)N + (size_t)j);
                    /* 先乘后加，不用 FMA：FMA 只舍入一次，会改变结果 */
                    acc = _mm256_add_ps(acc, _mm256_mul_ps(a, b));
                }
                _mm256_storeu_ps(crow + j, acc);
            }
            for (; j < N; j++) {
                float acc = 0.0f;
                for (k = 0; k < K; k++) {
                    acc += arow[k] * B[(size_t)k * (size_t)N + (size_t)j];
                }
                crow[j] = acc;
            }
        }
    }
    return AICAM_OK;
#else
    return AICAM_ERR_UNSUPPORTED;
#endif
}

aicam_status aicam_gemm_f32_auto(const float *A, int M, int K,
                                 const float *B, int N, float *C,
                                 const char **kernel_name)
{
    aicam_cpu_info cpu;

    aicam_cpu_probe(&cpu);
    if (cpu.has_avx2) {
        if (aicam_gemm_f32_avx2(A, M, K, B, N, C) == AICAM_OK) {
            if (kernel_name != NULL) {
                *kernel_name = "gemm.avx2";
            }
            return AICAM_OK;
        }
    }
    if (kernel_name != NULL) {
        *kernel_name = "gemm.ref";
    }
    return aicam_gemm_f32(A, M, K, B, N, C);
}
