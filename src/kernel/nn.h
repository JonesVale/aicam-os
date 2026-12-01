/* kernel/nn.h —— 视觉塔的算子层（A-08 续）
 *
 * 只做 ViT 里真正出现的那几件事：LayerNorm、quick-GELU、softmax、
 * 多头自注意力、MLP 与残差。所有函数吃 f32 连续内存、按行主序，
 * 不分配内存（scratch 由调用方给），不读全局状态，便于逐位复现与对拍。
 *
 * 口径说明：
 *  - quick-GELU = x * sigmoid(1.702x)，OpenAI CLIP 的 ViT 用这个，不是 erf 版本；
 *    两者差在 1e-3 量级，混用会让逐层判据失效，所以只提供 quick 一种，
 *    需要 erf 时另开函数，不在这里偷偷切换。
 *  - LayerNorm 的方差用"除以 n"（总体方差），eps 加在分母内、开方前。
 *  - softmax 逐行减去行最大值再取指数：避免 exp 上溢，且不改变数学结果。
 */
#ifndef AICAM_KERNEL_NN_H
#define AICAM_KERNEL_NN_H

#include "common/base.h"
#include "common/err.h"

void aicam_layernorm_f32(const float *x, float *out, int n, const float *w, const float *b,
                         float eps);

void aicam_quick_gelu_f32(const float *x, float *out, int n);

/* y[rows][out_cols] = x[rows][in_cols] · w[out_cols][in_cols]ᵀ + b（行主序） */
void aicam_linear_f32(const float *x, int rows, int in_cols, const float *w, const float *b,
                      int out_cols, float *y);

/* 行内 softmax，len 个元素，原地可（in == out） */
aicam_status aicam_softmax_f32(const float *in, float *out, int len);

/* 多头自注意力。q/k/v 可以是同一块缓冲里的三个切片（ViT 的 QKV 融合矩阵就是这样），
 * 所以用 stride 表示"同一 token 的下一行在哪"。scores 是调用方给的 seq_len 个 float 的
 * 临时缓冲，不能与 out 重叠。 */
aicam_status aicam_attention_f32(const float *q, const float *k, const float *v,
                                 int seq_len, int d_model, int n_heads, size_t stride,
                                 float *out, float *scores);

typedef struct {
    int         seq_len;
    int         d_model;
    int         n_heads;
    int         mlp_dim;
    const float *ln1_w;
    const float *ln1_b;
    const float *ln2_w;
    const float *ln2_b;
    const float *qkv_w;   /* (3*d_model) × d_model */
    const float *qkv_b;   /* 3*d_model */
    const float *proj_w;  /* d_model × d_model */
    const float *proj_b;
    const float *fc1_w;   /* mlp_dim × d_model */
    const float *fc1_b;
    const float *fc2_w;   /* d_model × mlp_dim */
    const float *fc2_b;
    float        eps;
} aicam_vit_block;

/* scratch 需要多少个 float：normed + qkv + attn + hidden */
size_t aicam_vit_block_scratch(const aicam_vit_block *b);

aicam_status aicam_vit_block_fwd(const aicam_vit_block *b, const float *x, float *out,
                                 float *scratch, size_t scratch_floats);

#endif /* AICAM_KERNEL_NN_H */
