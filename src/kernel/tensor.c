/* kernel/tensor.c —— 张量容器与摘要（A-08 前置） */
#include "kernel/tensor.h"

#include <string.h>
#include <math.h>

#include "kernel/f16.h"

aicam_status aicam_tensor_alloc(aicam_arena *a, aicam_dtype dt,
                                int ndim, const int *dim, aicam_tensor *t)
{
    size_t count = 1u;
    size_t bytes;
    int    i;

    if (a == NULL || t == NULL || dim == NULL) {
        return AICAM_ERR_ARG;
    }
    if (ndim < 1 || ndim > 4) {
        return AICAM_ERR_ARG;
    }
    for (i = 0; i < ndim; i++) {
        if (dim[i] <= 0) {
            return AICAM_ERR_ARG;
        }
        count *= (size_t)dim[i];
    }

    bytes = count * (dt == AICAM_DT_F16 ? 2u : 4u);
    t->data = aicam_arena_alloc(a, bytes, 64u);
    if (t->data == NULL) {
        return AICAM_ERR_NOMEM;
    }
    t->dt = dt;
    t->ndim = ndim;
    t->count = count;
    for (i = 0; i < 4; i++) {
        t->dim[i] = (i < ndim) ? dim[i] : 0;
    }
    return AICAM_OK;
}

aicam_status aicam_tensor_fill_f32(aicam_tensor *t, const float *src, size_t n)
{
    size_t i;

    if (t == NULL || src == NULL || t->data == NULL) {
        return AICAM_ERR_ARG;
    }
    if (n != t->count) {
        return AICAM_ERR_ARG;
    }
    if (t->dt == AICAM_DT_F32) {
        (void)memcpy(t->data, src, t->count * sizeof(float));
    } else {
        uint16_t *dst = (uint16_t *)t->data;
        for (i = 0; i < n; i++) {
            dst[i] = aicam_f32_to_f16(src[i]);
        }
    }
    return AICAM_OK;
}

float aicam_tensor_get_f32(const aicam_tensor *t, size_t i)
{
    if (t == NULL || t->data == NULL || i >= t->count) {
        return (float)NAN;
    }
    if (t->dt == AICAM_DT_F32) {
        return ((const float *)t->data)[i];
    }
    return aicam_f16_to_f32(((const uint16_t *)t->data)[i]);
}

uint64_t aicam_tensor_checksum(const aicam_tensor *t)
{
    /* 规范 FNV-1a 64 基值：外部按规范复算必须得到同一个数，
     * 否则"可复算"就退化成"必须用我们的实现" */
    uint64_t sum = 14695981039346656037ull;
    size_t   i;

    if (t == NULL || t->data == NULL) {
        return 0u;
    }
    for (i = 0; i < t->count; i++) {
        float    v = aicam_tensor_get_f32(t, i);
        uint32_t bits;
        (void)memcpy(&bits, &v, sizeof bits);
        sum = (sum ^ (uint64_t)bits) * 1099511628211ull;
    }
    return sum;
}

aicam_status aicam_tensor_stats(const aicam_tensor *t, float *out_min, float *out_max, double *out_mean)
{
    double acc = 0.0;
    float  lo;
    float  hi;
    size_t i;

    if (t == NULL || t->data == NULL || t->count == 0u) {
        return AICAM_ERR_ARG;
    }

    lo = aicam_tensor_get_f32(t, 0u);
    hi = lo;
    for (i = 0; i < t->count; i++) {
        float v = aicam_tensor_get_f32(t, i);
        if (v < lo) { lo = v; }
        if (v > hi) { hi = v; }
        acc += (double)v;
    }
    if (out_min != NULL) { *out_min = lo; }
    if (out_max != NULL) { *out_max = hi; }
    if (out_mean != NULL) { *out_mean = acc / (double)t->count; }
    return AICAM_OK;
}
