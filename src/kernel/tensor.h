/* kernel/tensor.h —— 张量容器（A-08 前置）
 *
 * 只管三件事：布局（NCHW 至多 4 维）、存取（f16/f32 两态）、摘要（校验和与统计）。
 * 不做广播、不做 stride 重排——这些一旦做进来，就成了"另一个框架"，
 * 而复核链路要的是一份能冻结的、可对拍的实现。
 *
 * 内存全部来自竞技场：张量不持有所有权，arena reset 时一起清空。
 */
#ifndef AICAM_KERNEL_TENSOR_H
#define AICAM_KERNEL_TENSOR_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"

typedef enum {
    AICAM_DT_F32 = 0,
    AICAM_DT_F16 = 1
} aicam_dtype;

typedef struct {
    aicam_dtype dt;
    int         ndim;
    int         dim[4];
    size_t      count;
    void       *data;   /* 竞技场切出，64 字节对齐，行优先 */
} aicam_tensor;

aicam_status aicam_tensor_alloc(aicam_arena *a, aicam_dtype dt,
                                int ndim, const int *dim, aicam_tensor *t);

/* 按元素类型写入；src 为 f32 源，f16 张量会逐元素转换（四舍五入到偶）。 */
aicam_status aicam_tensor_fill_f32(aicam_tensor *t, const float *src, size_t n);

/* 读出单个元素（f16 时展开为 f32）。越界返回 NaN，不返回不可辨的值。 */
float aicam_tensor_get_f32(const aicam_tensor *t, size_t i);

/* 摘要：先把值规范化成 f32 位模式，再做 FNV-1a。
 * 这样同一批数值无论存在 f16 还是 f32 里都给出同一个校验和——
 * 对拍时"精度档位不同"不会伪装成"结果不同"。 */
uint64_t aicam_tensor_checksum(const aicam_tensor *t);

/* 统计：min/max 与均值（均值用 double 累加，累加次序固定）。空张量返回 ERR_ARG。 */
aicam_status aicam_tensor_stats(const aicam_tensor *t, float *out_min, float *out_max, double *out_mean);

#endif /* AICAM_KERNEL_TENSOR_H */
