/* kernel/nn.c —— 视觉塔算子（A-08 续） */
#include "kernel/nn.h"

#include <math.h>
#include <string.h>

void aicam_layernorm_f32(const float *x, float *out, int n, const float *w, const float *b,
                         float eps)
{
    double sum = 0.0;
    double sq = 0.0;
    double mean;
    double var;
    double inv;
    int    i;

    if (x == NULL || out == NULL || n <= 0) {
        return;
    }
    for (i = 0; i < n; i++) {
        sum += (double)x[i];
        sq += (double)x[i] * (double)x[i];
    }
    mean = sum / (double)n;
    /* 总体方差：E[x²] - mean²。不用两遍法是为了少读一遍内存，
     * 但把累加放在 double 里，避免 1e-3 判据被 f32 累加吃掉。 */
    var = sq / (double)n - mean * mean;
    if (var < 0.0) {
        var = 0.0;   /* 恒值行会出现 -1e-18 这类负数，钳到 0 */
    }
    inv = 1.0 / sqrt(var + (double)eps);
    for (i = 0; i < n; i++) {
        double v = ((double)x[i] - mean) * inv;
        if (w != NULL) {
            v *= (double)w[i];
        }
        if (b != NULL) {
            v += (double)b[i];
        }
        out[i] = (float)v;
    }
}

void aicam_quick_gelu_f32(const float *x, float *out, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        double v = (double)x[i];
        double s = 1.0 / (1.0 + exp(-1.702 * v));
        out[i] = (float)(v * s);
    }
}

aicam_status aicam_softmax_f32(const float *in, float *out, int len)
{
    float  maxv;
    double sum;
    int    i;

    if (in == NULL || out == NULL || len <= 0) {
        return AICAM_ERR_ARG;
    }
    maxv = in[0];
    for (i = 1; i < len; i++) {
        if (in[i] > maxv) {
            maxv = in[i];
        }
        if (isnan(in[i]) || isinf(in[i])) {
            return AICAM_ERR_NUMERIC;
        }
    }
    if (isnan(maxv) || isinf(maxv)) {
        return AICAM_ERR_NUMERIC;
    }
    sum = 0.0;
    for (i = 0; i < len; i++) {
        double e = exp((double)in[i] - (double)maxv);
        out[i] = (float)e;
        sum += e;
    }
    if (!(sum > 0.0)) {
        return AICAM_ERR_NUMERIC;
    }
    for (i = 0; i < len; i++) {
        out[i] = (float)((double)out[i] / sum);
    }
    return AICAM_OK;
}

aicam_status aicam_attention_f32(const float *q, const float *k, const float *v,
                                 int seq_len, int d_model, int n_heads, size_t stride,
                                 float *out, float *scores)
{
    int head_dim;
    int hh;
    int i;
    int j;
    int t;
    double scale;

    if (q == NULL || k == NULL || v == NULL || out == NULL || scores == NULL) {
        return AICAM_ERR_ARG;
    }
    if (seq_len <= 0 || d_model <= 0 || n_heads <= 0 || d_model % n_heads != 0) {
        return AICAM_ERR_ARG;
    }
    if (stride < (size_t)d_model) {
        return AICAM_ERR_ARG;
    }
    head_dim = d_model / n_heads;
    scale = 1.0 / sqrt((double)head_dim);

    for (hh = 0; hh < n_heads; hh++) {
        for (i = 0; i < seq_len; i++) {
            const float *qrow = q + (size_t)i * stride + (size_t)(hh * head_dim);
            for (j = 0; j < seq_len; j++) {
                const float *krow = k + (size_t)j * stride + (size_t)(hh * head_dim);
                double       acc = 0.0;
                for (t = 0; t < head_dim; t++) {
                    acc += (double)qrow[t] * (double)krow[t];
                }
                scores[j] = (float)(acc * scale);
            }
            if (aicam_softmax_f32(scores, scores, seq_len) != AICAM_OK) {
                return AICAM_ERR_NUMERIC;
            }
            for (t = 0; t < head_dim; t++) {
                double acc = 0.0;
                for (j = 0; j < seq_len; j++) {
                    const float *vrow = v + (size_t)j * stride + (size_t)(hh * head_dim);
                    acc += (double)scores[j] * (double)vrow[t];
                }
                out[(size_t)i * (size_t)d_model + (size_t)(hh * head_dim) + (size_t)t] =
                    (float)acc;
            }
        }
    }
    return AICAM_OK;
}

/* y[rows][out] = x[rows][in] · w[out][in]ᵀ + b */
static void linear(const float *x, int rows, int in, const float *w, const float *b, int out,
                   float *y)
{
    int r;
    int o;
    int k;

    for (r = 0; r < rows; r++) {
        const float *xr = x + (size_t)r * (size_t)in;
        float       *yr = y + (size_t)r * (size_t)out;
        for (o = 0; o < out; o++) {
            const float *wo = w + (size_t)o * (size_t)in;
            double       acc = 0.0;
            for (k = 0; k < in; k++) {
                acc += (double)xr[k] * (double)wo[k];
            }
            if (b != NULL) {
                acc += (double)b[o];
            }
            yr[o] = (float)acc;
        }
    }
}

void aicam_linear_f32(const float *x, int rows, int in_cols, const float *w, const float *b,
                      int out_cols, float *y)
{
    if (x == NULL || w == NULL || y == NULL || rows <= 0 || in_cols <= 0 || out_cols <= 0) {
        return;
    }
    linear(x, rows, in_cols, w, b, out_cols, y);
}

size_t aicam_vit_block_scratch(const aicam_vit_block *b)
{
    size_t seq;
    size_t d;
    size_t m;

    if (b == NULL || b->seq_len <= 0 || b->d_model <= 0 || b->mlp_dim <= 0) {
        return 0u;
    }
    seq = (size_t)b->seq_len;
    d = (size_t)b->d_model;
    m = (size_t)b->mlp_dim;
    return seq * d + seq * 3u * d + seq * d + seq * m + seq;
}

aicam_status aicam_vit_block_fwd(const aicam_vit_block *b, const float *x, float *out,
                                 float *scratch, size_t scratch_floats)
{
    size_t   seq;
    size_t   d;
    size_t   m;
    float   *normed;
    float   *qkv;
    float   *attn;
    float   *hidden;
    float   *scores;
    int      r;

    if (b == NULL || x == NULL || out == NULL || scratch == NULL) {
        return AICAM_ERR_ARG;
    }
    if (b->seq_len <= 0 || b->d_model <= 0 || b->mlp_dim <= 0 || b->n_heads <= 0) {
        return AICAM_ERR_ARG;
    }
    if (b->d_model % b->n_heads != 0) {
        return AICAM_ERR_ARG;
    }
    if (aicam_vit_block_scratch(b) == 0u || aicam_vit_block_scratch(b) > scratch_floats) {
        return AICAM_ERR_NOMEM;
    }
    if (b->ln1_w == NULL || b->ln1_b == NULL || b->ln2_w == NULL || b->ln2_b == NULL
        || b->qkv_w == NULL || b->qkv_b == NULL || b->proj_w == NULL || b->proj_b == NULL
        || b->fc1_w == NULL || b->fc1_b == NULL || b->fc2_w == NULL || b->fc2_b == NULL) {
        return AICAM_ERR_ARG;
    }

    seq = (size_t)b->seq_len;
    d = (size_t)b->d_model;
    m = (size_t)b->mlp_dim;

    normed = scratch;
    qkv = normed + seq * d;
    attn = qkv + seq * 3u * d;
    hidden = attn + seq * d;
    scores = hidden + seq * m;

    /* 1) LN1 */
    for (r = 0; r < b->seq_len; r++) {
        aicam_layernorm_f32(x + (size_t)r * d, normed + (size_t)r * d, b->d_model, b->ln1_w,
                            b->ln1_b, b->eps);
    }
    /* 2) QKV */
    linear(normed, b->seq_len, b->d_model, b->qkv_w, b->qkv_b, 3 * b->d_model, qkv);

    /* 3) 多头自注意力：Q/K/V 是同一块 QKV 行里的三个切片，stride = 3*d */
    {
        aicam_status st = aicam_attention_f32(qkv, qkv + (size_t)d, qkv + (size_t)2u * d,
                                             b->seq_len, b->d_model, b->n_heads,
                                             (size_t)3u * d, attn, scores);
        if (st != AICAM_OK) {
            return st;
        }
    }

    /* 4) 输出投影 + 残差 */
    linear(attn, b->seq_len, b->d_model, b->proj_w, b->proj_b, b->d_model, hidden);
    for (r = 0; r < (int)(seq * d); r++) {
        out[r] = x[r] + hidden[r];
    }

    /* 5) LN2 */
    for (r = 0; r < b->seq_len; r++) {
        aicam_layernorm_f32(out + (size_t)r * d, normed + (size_t)r * d, b->d_model, b->ln2_w,
                            b->ln2_b, b->eps);
    }
    /* 6) MLP 第一层 + quick-GELU */
    linear(normed, b->seq_len, b->d_model, b->fc1_w, b->fc1_b, b->mlp_dim, hidden);
    aicam_quick_gelu_f32(hidden, hidden, (int)(seq * m));
    /* 7) MLP 第二层 + 残差 */
    {
        float *proj2 = attn;   /* attn 已用完，复用它接第二层输出 */
        linear(hidden, b->seq_len, b->mlp_dim, b->fc2_w, b->fc2_b, b->d_model, proj2);
        for (r = 0; r < (int)(seq * d); r++) {
            out[r] += proj2[r];
        }
    }
    return AICAM_OK;
}
