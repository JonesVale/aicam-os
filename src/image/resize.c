/* image/resize.c —— 定点双线性缩放（A-05） */
#include "image/resize.h"

#include <string.h>

#define RESIZE_BITS 12
#define RESIZE_ONE  (1 << RESIZE_BITS)
#define RESIZE_HALF (1 << (RESIZE_BITS - 1))

/* 目标坐标 → 源坐标（以 1/4096 像素为单位）。
 * 半像素中心映射：sx = (dx + 0.5) * sw / dw - 0.5，再钳到 [0, sw-1]。
 * 用 int64 做中间量，避免大图上 (2*dx+1)*sw 溢出后出现平台相关的截断。 */
static long long src_coord_fp(int d, int dn, int sn)
{
    long long num = ((long long)(2 * d) + 1) * (long long)sn * (long long)(RESIZE_ONE / 2);
    long long val = num / (long long)dn - (long long)(RESIZE_ONE / 2);
    long long max = (long long)(sn - 1) * (long long)RESIZE_ONE;

    if (val < 0) {
        val = 0;
    } else if (val > max) {
        val = max;
    }
    return val;
}

aicam_status aicam_resize_bilinear(const uint8_t *src, int sw, int sh, int src_stride,
                                   uint8_t *dst, int dw, int dh, int dst_stride)
{
    int x;
    int y;

    if (src == NULL || dst == NULL) {
        return AICAM_ERR_ARG;
    }
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
        return AICAM_ERR_ARG;
    }
    if (src_stride < sw || dst_stride < dw) {
        return AICAM_ERR_ARG;
    }

    for (y = 0; y < dh; y++) {
        long long fy_fp = src_coord_fp(y, dh, sh);
        int       sy0 = (int)(fy_fp >> RESIZE_BITS);
        int       fy = (int)(fy_fp & (RESIZE_ONE - 1));
        int       sy1 = (sy0 + 1 < sh) ? sy0 + 1 : sy0;
        const uint8_t *row0 = src + (size_t)sy0 * (size_t)src_stride * 3u;
        const uint8_t *row1 = src + (size_t)sy1 * (size_t)src_stride * 3u;
        uint8_t       *orow = dst + (size_t)y * (size_t)dst_stride * 3u;

        for (x = 0; x < dw; x++) {
            long long fx_fp = src_coord_fp(x, dw, sw);
            int       sx0 = (int)(fx_fp >> RESIZE_BITS);
            int       fx = (int)(fx_fp & (RESIZE_ONE - 1));
            int       sx1 = (sx0 + 1 < sw) ? sx0 + 1 : sx0;
            int       k;

            for (k = 0; k < 3; k++) {
                /* 先横后纵，每级权重都是定点的，累加次序固定 */
                long long h0 = (long long)row0[(size_t)sx0 * 3u + (size_t)k] * (RESIZE_ONE - fx)
                             + (long long)row0[(size_t)sx1 * 3u + (size_t)k] * fx;
                long long h1 = (long long)row1[(size_t)sx0 * 3u + (size_t)k] * (RESIZE_ONE - fx)
                             + (long long)row1[(size_t)sx1 * 3u + (size_t)k] * fx;
                long long v = h0 * (RESIZE_ONE - fy) + h1 * fy
                            + (long long)(1 << (2 * RESIZE_BITS - 1));
                v >>= 2 * RESIZE_BITS;
                if (v < 0) {
                    v = 0;
                } else if (v > 255) {
                    v = 255;
                }
                orow[(size_t)x * 3u + (size_t)k] = (uint8_t)v;
            }
        }
    }
    return AICAM_OK;
}
