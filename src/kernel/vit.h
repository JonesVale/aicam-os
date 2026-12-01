/* kernel/vit.h —— 整塔装配（A-08 续）
 *
 * 顺序按 CLIP ViT 的口径写死，不按"看起来合理"的顺序：
 *   patch embed → 首 token 放 CLS 向量 → 加位置编码 → pre-LN
 *   → N 个 block（每个自带 LN1/LN2）→ post-LN → 取 CLS 作为 pooled 输出。
 *
 * 为什么 CLS 在加位置编码之前插入：CLIP 里 class embedding 与 patch token 是同一个
 * 序列的第 0 位，位置编码有 S 行（含第 0 位）。顺序错了，第一层 attention 就读到
 * 不同的序列，后面所有层跟着错，而且不会报错——所以这里只提供一种顺序。
 *
 * 输入图像是已归一化的 CHW（3×H×W），patch 必须整除 H 与 W，否则报 ERR_ARG，
 * 不做补边（补边会在边界造出假像素，复核链路不接受）。
 */
#ifndef AICAM_KERNEL_VIT_H
#define AICAM_KERNEL_VIT_H

#include "common/base.h"
#include "common/err.h"
#include "kernel/nn.h"
#include "kernel/tensor.h"

typedef struct {
    int         h;
    int         w;
    int         patch;
    int         d_model;
    int         n_heads;
    int         mlp_dim;
    int         n_layers;
    int         grid_h;
    int         grid_w;
    int         seq_len;        /* 1 + grid_h*grid_w */
    const aicam_tensor *patch_w;   /* [d][3*P*P]，c·P·P + dy·P + dx */
    const float *patch_b;
    const float *cls_emb;       /* d */
    const float *pos_emb;       /* seq_len × d */
    const float *ln_pre_w;
    const float *ln_pre_b;
    const float *ln_post_w;
    const float *ln_post_b;
    const aicam_vit_block *blocks;   /* n_layers 个 */
    float       eps;
    uint64_t   *trace;          /* 可选：每层输出指纹，见 aicam_vit_trace_bind */
    int         trace_cap;
} aicam_vit;

/* 逐层轨迹（可选）：绑定一块 (n_layers + 2) 个 uint64 的缓冲，fwd 时按
 * [0]=patch embed、[1..n]=每个 block 输出、[n+1]=pooled 填指纹。
 *
 * 只在需要"两份记录的差异落到第几层"时才绑（B-11 对拍的细粒度）。
 * 不绑定则整条判定路径一行多余计算都没有——轨迹是哈希，不会改变任何数值结果。 */
void aicam_vit_trace_bind(aicam_vit *v, uint64_t *trace, int cap);


size_t aicam_vit_scratch(const aicam_vit *v);

/* 输出 pooled：d 个 float（post-LN 之后的 CLS 行） */
aicam_status aicam_vit_fwd(const aicam_vit *v, const float *chw, float *pooled,
                           float *scratch, size_t scratch_floats);

#endif /* AICAM_KERNEL_VIT_H */
