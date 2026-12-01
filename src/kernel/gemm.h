/* kernel/gemm.h —— 参考矩阵乘与 AVX2 版本（A-08 / A-09）
 *
 * 参考版是标量点积，作用是给 AVX2 版提供对拍基线。累加次序写死为 (i, j, k)；
 * 不允许编译器重排，也不允许 FMA 收缩（build/flags.mk 已关）。
 * 方阵、非方阵、N 不是 8 倍数都要能算。
 *
 * 布局：A 是 M×K 行优先，B 是 K×N 行优先，C 是 M×N 行优先；三者不得重叠。
 *
 * AVX2 版刻意不做"每 4 个 k 打包成 FMA 链"的改写：那种写法的累加次序与参考不同，
 * 结果只能"接近"。这里只把 j 方向向量化，每个输出元素仍是 k 升序、单累加器，
 * 因此与参考实现逐位相同——对拍时可以直接比内存，不必设容差。
 */
#ifndef AICAM_KERNEL_GEMM_H
#define AICAM_KERNEL_GEMM_H

#include "common/base.h"
#include "common/err.h"

aicam_status aicam_gemm_f32(const float *A, int M, int K,
                            const float *B, int N, float *C);

/* AVX2 路径。CPU 不带 AVX2 时返回 ERR_UNSUPPORTED，不静默退化成参考实现。 */
aicam_status aicam_gemm_f32_avx2(const float *A, int M, int K,
                                 const float *B, int N, float *C);

/* 按 CPU 能力选路。选了哪条要能被记下来（证据里的 kernel 字段）。 */
aicam_status aicam_gemm_f32_auto(const float *A, int M, int K,
                                 const float *B, int N, float *C,
                                 const char **kernel_name);

#endif /* AICAM_KERNEL_GEMM_H */
