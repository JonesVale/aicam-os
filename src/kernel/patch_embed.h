/* kernel/patch_embed.h —— 视觉塔第一层（A-08）
 *
 * ViT 的 patch embed 等价于"按 P×P 切块、每块展平成 3·P·P 维、再做一次线性投影"。
 * 这里不借助 im2col，直接在 NCHW 上做点积：省一次大缓冲，也让内存峰值可核算。
 *
 * 输出布局：out[D][gh][gw]（即 NCHW 的 1×D×gh×gw），patch 顺序为行优先 (py, px)。
 * 权重布局：[D][3·P·P]，其中通道维在前：c·P·P + dy·P + dx。
 *
 * 权重可以是 f16 或 f32：走 aicam_tensor_get_f32，f16 逐元素展开。
 * 这一版是参考实现（正确优先），AVX2 版本在 A-09 另外开函数，两者对拍。
 */
#ifndef AICAM_KERNEL_PATCH_EMBED_H
#define AICAM_KERNEL_PATCH_EMBED_H

#include "common/base.h"
#include "common/err.h"
#include "kernel/tensor.h"

aicam_status aicam_patch_embed(const float *chw, int h, int w, int patch,
                               const aicam_tensor *weights, const float *bias,
                               float *out);

#endif /* AICAM_KERNEL_PATCH_EMBED_H */
