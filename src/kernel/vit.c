/* kernel/vit.c —— 整塔装配（A-08 续） */
#include "kernel/vit.h"

#include <math.h>
#include <string.h>

#include "kernel/patch_embed.h"

/* 逐层指纹：FNV-1a 64，按 f32 位模式喂。用位模式而不是"转成 double 再哈希"，
 * 因为要能分辨 1 ulp 的差异——那正是"两台机器结果不同"最容易被解释成噪声、
 * 却真实存在的地方。 */
static uint64_t fnv_floats(const float *p, size_t n)
{
    uint64_t h = 14695981039346656037ull;
    size_t   i;
    for (i = 0; i < n; i++) {
        uint32_t v;
        (void)memcpy(&v, &p[i], sizeof v);
        h ^= (uint64_t)v;
        h *= 1099511628211ull;
    }
    return h;
}

void aicam_vit_trace_bind(aicam_vit *v, uint64_t *trace, int cap)
{
    if (v == NULL) {
        return;
    }
    v->trace = trace;
    v->trace_cap = (trace != NULL) ? cap : 0;
}

size_t aicam_vit_scratch(const aicam_vit *v)
{
    size_t seq;
    size_t d;
    size_t need;

    if (v == NULL || v->seq_len <= 0 || v->d_model <= 0) {
        return 0u;
    }
    seq = (size_t)v->seq_len;
    d = (size_t)v->d_model;
    /* tokens ×2（乒乓）+ block scratch（含它自己的 scores） */
    need = seq * d * 2u + aicam_vit_block_scratch(v->blocks);
    /* patch embed 的输出（d × tokens）也放这里，算完再搬到序列里 */
    need += (size_t)v->d_model * seq;
    return need;
}

aicam_status aicam_vit_fwd(const aicam_vit *v, const float *chw, float *pooled,
                           float *scratch, size_t scratch_floats)
{
    size_t      seq;
    size_t      d;
    size_t      need;
    float      *patches;
    float      *x;
    float      *tmp;
    float      *block_scratch;
    aicam_status st;
    int         r;
    int         k;
    int         layer;

    if (v == NULL || chw == NULL || pooled == NULL || scratch == NULL) {
        return AICAM_ERR_ARG;
    }
    if (v->h <= 0 || v->w <= 0 || v->patch <= 0 || v->d_model <= 0 || v->n_heads <= 0
        || v->mlp_dim <= 0 || v->n_layers <= 0) {
        return AICAM_ERR_ARG;
    }
    if (v->h % v->patch != 0 || v->w % v->patch != 0) {
        return AICAM_ERR_ARG;
    }
    if (v->patch_w == NULL || v->cls_emb == NULL || v->pos_emb == NULL
        || v->ln_pre_w == NULL || v->ln_pre_b == NULL || v->ln_post_w == NULL
        || v->ln_post_b == NULL || v->blocks == NULL) {
        return AICAM_ERR_ARG;
    }
    {
        int gh = v->h / v->patch;
        int gw = v->w / v->patch;
        if (gh != v->grid_h || gw != v->grid_w || v->seq_len != 1 + gh * gw) {
            return AICAM_ERR_ARG;   /* 结构字段与实际尺寸对不上，不猜 */
        }
    }

    seq = (size_t)v->seq_len;
    d = (size_t)v->d_model;
    need = aicam_vit_scratch(v);
    if (need == 0u || need > scratch_floats) {
        return AICAM_ERR_NOMEM;
    }

    x = scratch;
    tmp = x + seq * d;
    patches = tmp + seq * d;
    block_scratch = patches + d * seq;

    /* 1) patch embed：输出 [d][gh][gw] */
    st = aicam_patch_embed(chw, v->h, v->w, v->patch, v->patch_w, v->patch_b, patches);
    if (st != AICAM_OK) {
        return st;
    }
    if (v->trace != NULL && v->trace_cap >= v->n_layers + 2) {
        v->trace[0] = fnv_floats(patches, (size_t)v->d_model * (seq - 1u));
    }

    /* 2) 第 0 位 CLS，其余按行优先 (py,px) 搬进去；3) 加位置编码 */
    for (k = 0; k < v->d_model; k++) {
        x[k] = v->cls_emb[k] + v->pos_emb[k];
    }
    for (r = 0; r < (int)(seq - 1u); r++) {
        for (k = 0; k < v->d_model; k++) {
            /* patches 是 [d][gh][gw]，第 r 个 token 在通道 k 上位于 k*seq-1 + r */
            x[(size_t)(r + 1) * d + (size_t)k] =
                patches[(size_t)k * (seq - 1u) + (size_t)r]
                + v->pos_emb[(size_t)(r + 1) * d + (size_t)k];
        }
    }

    /* 4) pre-LN */
    for (r = 0; r < (int)seq; r++) {
        aicam_layernorm_f32(x + (size_t)r * d, x + (size_t)r * d, v->d_model, v->ln_pre_w,
                            v->ln_pre_b, v->eps);
    }

    /* 5) 逐层前向，乒乓：x → tmp → x */
    for (layer = 0; layer < v->n_layers; layer++) {
        st = aicam_vit_block_fwd(&v->blocks[layer], x, tmp, block_scratch,
                                 aicam_vit_block_scratch(&v->blocks[layer]));
        if (st != AICAM_OK) {
            return st;
        }
        (void)memcpy(x, tmp, seq * d * sizeof(float));
        if (v->trace != NULL && v->trace_cap >= v->n_layers + 2) {
            v->trace[1 + layer] = fnv_floats(x, seq * d);
        }
    }

    /* 6) post-LN 只算 CLS 一行：pooled 只需要它，其余行算了也不进结果 */
    aicam_layernorm_f32(x, pooled, v->d_model, v->ln_post_w, v->ln_post_b, v->eps);
    if (v->trace != NULL && v->trace_cap >= v->n_layers + 2) {
        v->trace[v->n_layers + 1] = fnv_floats(pooled, d);
    }

    return AICAM_OK;
}
