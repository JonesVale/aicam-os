/* test/unit/test_vit.c —— A-08 续：整塔端到端
 *
 * 流程按 CLIP ViT：patch embed → 首 token 放 CLS → 加位置编码 → pre-LN
 *                → 2 个 block → post-LN → 取 CLS 作为 pooled。
 *
 * 参考由 test/tools/gen_vit_golden.py 用 numpy float64 独立算出（同口径、同顺序）。
 * 配置刻意极小（4×4 图、patch 2、d=4、2 头、MLP 8、2 层），但层数=2 足以验证
 * 乒乓缓冲与逐层串联——单层实现过不了"第二层读到第一层结果"这种错。
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "kernel/nn.h"
#include "kernel/patch_embed.h"
#include "kernel/vit.h"

#define H 4
#define W 4
#define PATCH 2
#define DIM 4
#define HEADS 2
#define MLP 8
#define LAYERS 2
#define SEQ 5
#define TOK 4

static const float INPUT[48] = {
    -0.5f, -0.300000012f, -0.100000001f, 0.100000001f,
    0.300000012f, 0.5f, -0.400000006f, -0.200000003f,
    0.0f, 0.200000003f, 0.400000006f, -0.5f,
    -0.300000012f, -0.100000001f, 0.100000001f, 0.300000012f,
    0.5f, -0.400000006f, -0.200000003f, 0.0f,
    0.200000003f, 0.400000006f, -0.5f, -0.300000012f,
    -0.100000001f, 0.100000001f, 0.300000012f, 0.5f,
    -0.400000006f, -0.200000003f, 0.0f, 0.200000003f,
    0.400000006f, -0.5f, -0.300000012f, -0.100000001f,
    0.100000001f, 0.300000012f, 0.5f, -0.400000006f,
    -0.200000003f, 0.0f, 0.200000003f, 0.400000006f,
    -0.5f, -0.300000012f, -0.100000001f, 0.100000001f
};
static float PATCH_W[48] = {
    -0.0500000007f, -0.0199999996f, 0.00999999978f, 0.0399999991f,
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f,
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f,
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f
};
static const float PATCH_B[4] = {
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f
};
static const float CLS[4] = {
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f
};
static const float POS[20] = {
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f,
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f,
    0.0299999993f, 0.0599999987f, -0.0799999982f, -0.0500000007f,
    -0.0199999996f, 0.00999999978f, 0.0399999991f, 0.0700000003f,
    -0.0700000003f, -0.0399999991f, -0.00999999978f, 0.0199999996f
};
static const float LNP_W[4] = {
    1.01999998f, 1.04999995f, 1.08000004f, 0.939999998f
};
static const float LNP_B[4] = {
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f
};
static const float LNO_W[4] = {
    0.970000029f, 1.0f, 1.02999997f, 1.05999994f
};
static const float LNO_B[4] = {
    0.0299999993f, 0.0599999987f, -0.0799999982f, -0.0500000007f
};
static const float L0_LN1_W[4] = {
    1.00999999f, 1.03999996f, 1.07000005f, 0.930000007f
};
static const float L0_LN1_B[4] = {
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f
};
static const float L0_LN2_W[4] = {
    0.959999979f, 0.99000001f, 1.01999998f, 1.04999995f
};
static const float L0_LN2_B[4] = {
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f
};
static const float L0_QKV_W[48] = {
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f,
    0.0299999993f, 0.0599999987f, -0.0799999982f, -0.0500000007f,
    -0.0199999996f, 0.00999999978f, 0.0399999991f, 0.0700000003f,
    -0.0700000003f, -0.0399999991f, -0.00999999978f, 0.0199999996f,
    0.0500000007f, 0.0799999982f, -0.0599999987f, -0.0299999993f,
    0.0f, 0.0299999993f, 0.0599999987f, -0.0799999982f,
    -0.0500000007f, -0.0199999996f, 0.00999999978f, 0.0399999991f,
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f
};
static const float L0_QKV_B[12] = {
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f
};
static const float L0_PROJ_W[16] = {
    0.0299999993f, 0.0599999987f, -0.0799999982f, -0.0500000007f,
    -0.0199999996f, 0.00999999978f, 0.0399999991f, 0.0700000003f,
    -0.0700000003f, -0.0399999991f, -0.00999999978f, 0.0199999996f,
    0.0500000007f, 0.0799999982f, -0.0599999987f, -0.0299999993f
};
static const float L0_PROJ_B[4] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f
};
static const float L0_FC1_W[32] = {
    -0.0199999996f, 0.00999999978f, 0.0399999991f, 0.0700000003f,
    -0.0700000003f, -0.0399999991f, -0.00999999978f, 0.0199999996f,
    0.0500000007f, 0.0799999982f, -0.0599999987f, -0.0299999993f,
    0.0f, 0.0299999993f, 0.0599999987f, -0.0799999982f,
    -0.0500000007f, -0.0199999996f, 0.00999999978f, 0.0399999991f,
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f
};
static const float L0_FC1_B[8] = {
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f
};
static const float L0_FC2_W[32] = {
    -0.0700000003f, -0.0399999991f, -0.00999999978f, 0.0199999996f,
    0.0500000007f, 0.0799999982f, -0.0599999987f, -0.0299999993f,
    0.0f, 0.0299999993f, 0.0599999987f, -0.0799999982f,
    -0.0500000007f, -0.0199999996f, 0.00999999978f, 0.0399999991f,
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f
};
static const float L0_FC2_B[4] = {
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f
};
static const float L1_LN1_W[4] = {
    0.930000007f, 0.959999979f, 0.99000001f, 1.01999998f
};
static const float L1_LN1_B[4] = {
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f
};
static const float L1_LN2_W[4] = {
    1.04999995f, 1.08000004f, 0.939999998f, 0.970000029f
};
static const float L1_LN2_B[4] = {
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f
};
static const float L1_QKV_W[48] = {
    0.0f, 0.0299999993f, 0.0599999987f, -0.0799999982f,
    -0.0500000007f, -0.0199999996f, 0.00999999978f, 0.0399999991f,
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f,
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f
};
static const float L1_QKV_B[12] = {
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f,
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f
};
static const float L1_PROJ_W[16] = {
    -0.0500000007f, -0.0199999996f, 0.00999999978f, 0.0399999991f,
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f
};
static const float L1_PROJ_B[4] = {
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f
};
static const float L1_FC1_W[32] = {
    0.0700000003f, -0.0700000003f, -0.0399999991f, -0.00999999978f,
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f
};
static const float L1_FC1_B[8] = {
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f,
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f
};
static const float L1_FC2_W[32] = {
    0.0199999996f, 0.0500000007f, 0.0799999982f, -0.0599999987f,
    -0.0299999993f, 0.0f, 0.0299999993f, 0.0599999987f,
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f
};
static const float L1_FC2_B[4] = {
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f
};
static const float EXPECT_PATCHES[16] = {
    0.0879999995f, 0.063000001f, -0.023f, 0.00700000022f,
    0.0359999985f, 0.00400000019f, 0.0729999989f, 0.0410000011f,
    0.171000004f, 0.0130000003f, 0.0670000017f, 0.0410000011f,
    -0.0340000018f, -0.130999997f, -0.0920000002f, -0.112000003f
};
static const float EXPECT_POOLED[4] = {
    0.856104732f, -1.49624622f, -0.283412397f, 0.906204462f
};

typedef struct {
    const float *ln1_w;
    const float *ln1_b;
    const float *ln2_w;
    const float *ln2_b;
    const float *qkv_w;
    const float *qkv_b;
    const float *proj_w;
    const float *proj_b;
    const float *fc1_w;
    const float *fc1_b;
    const float *fc2_w;
    const float *fc2_b;
} layer_w;

static const layer_w LAYER_W[LAYERS] = {
    { L0_LN1_W, L0_LN1_B, L0_LN2_W, L0_LN2_B, L0_QKV_W, L0_QKV_B, L0_PROJ_W, L0_PROJ_B, L0_FC1_W, L0_FC1_B, L0_FC2_W, L0_FC2_B },
    { L1_LN1_W, L1_LN1_B, L1_LN2_W, L1_LN2_B, L1_QKV_W, L1_QKV_B, L1_PROJ_W, L1_PROJ_B, L1_FC1_W, L1_FC1_B, L1_FC2_W, L1_FC2_B }
};

static int close_to(const float *got, const float *want, int n, float tol, const char *tag)
{
    float maxd = 0.0f;
    int   i;
    for (i = 0; i < n; i++) {
        float d = fabsf(got[i] - want[i]);
        if (d > maxd) {
            maxd = d;
        }
        CHECK(d <= tol);
    }
    printf("[%s] max|diff| = %.3e (tol %.0e)\n", tag, (double)maxd, (double)tol);
    return 0;
}

int main(void)
{
    aicam_tensor   patch_w;
    aicam_vit_block blocks[LAYERS];
    aicam_vit      net;
    float          scratch[1024];
    float          pooled[DIM];
    aicam_status   st;
    int            i;

    /* patch 权重挂成 2 维张量：[d][3·P·P]；元素类型 f32 */
    patch_w.dt = AICAM_DT_F32;
    patch_w.ndim = 2;
    patch_w.dim[0] = DIM;
    patch_w.dim[1] = 3 * PATCH * PATCH;
    patch_w.dim[2] = 0;
    patch_w.dim[3] = 0;
    patch_w.count = (size_t)DIM * 3u * PATCH * PATCH;
    patch_w.data = PATCH_W;

    for (i = 0; i < LAYERS; i++) {
        blocks[i].seq_len = SEQ;
        blocks[i].d_model = DIM;
        blocks[i].n_heads = HEADS;
        blocks[i].mlp_dim = MLP;
        blocks[i].eps = 1e-5f;
        blocks[i].ln1_w = LAYER_W[i].ln1_w;
        blocks[i].ln1_b = LAYER_W[i].ln1_b;
        blocks[i].ln2_w = LAYER_W[i].ln2_w;
        blocks[i].ln2_b = LAYER_W[i].ln2_b;
        blocks[i].qkv_w = LAYER_W[i].qkv_w;
        blocks[i].qkv_b = LAYER_W[i].qkv_b;
        blocks[i].proj_w = LAYER_W[i].proj_w;
        blocks[i].proj_b = LAYER_W[i].proj_b;
        blocks[i].fc1_w = LAYER_W[i].fc1_w;
        blocks[i].fc1_b = LAYER_W[i].fc1_b;
        blocks[i].fc2_w = LAYER_W[i].fc2_w;
        blocks[i].fc2_b = LAYER_W[i].fc2_b;
    }

    net.h = H;
    net.w = W;
    net.patch = PATCH;
    net.d_model = DIM;
    net.n_heads = HEADS;
    net.mlp_dim = MLP;
    net.n_layers = LAYERS;
    net.grid_h = H / PATCH;
    net.grid_w = W / PATCH;
    net.seq_len = SEQ;
    net.patch_w = &patch_w;
    net.patch_b = PATCH_B;
    net.cls_emb = CLS;
    net.pos_emb = POS;
    net.ln_pre_w = LNP_W;
    net.ln_pre_b = LNP_B;
    net.ln_post_w = LNO_W;
    net.ln_post_b = LNO_B;
    net.blocks = blocks;
    net.eps = 1e-5f;

    CHECK_EQ_INT((int)aicam_vit_scratch(&net) > 0, 1);
    /* scratch 不足必须报 NOMEM，不许越界写 */
    CHECK_EQ_INT(aicam_vit_fwd(&net, INPUT, pooled, scratch, 5u), AICAM_ERR_NOMEM);
    /* grid 字段与实际尺寸不符：拒绝，不按"猜一个"跑 */
    net.grid_h = 3;
    CHECK_EQ_INT(aicam_vit_fwd(&net, INPUT, pooled, scratch, 1024u), AICAM_ERR_ARG);
    net.grid_h = H / PATCH;
    /* patch 不整除：拒绝，不补边 */
    net.patch = 3;
    CHECK_EQ_INT(aicam_vit_fwd(&net, INPUT, pooled, scratch, 1024u), AICAM_ERR_ARG);
    net.patch = PATCH;

    st = aicam_vit_fwd(&net, INPUT, pooled, scratch, 1024u);
    CHECK_EQ_INT(st, AICAM_OK);
    if (st == AICAM_OK) {
        close_to(pooled, EXPECT_POOLED, DIM, 1e-5f, "vit pooled");
    }
    /* patch embed 单独对拍：输出是 [d][gh][gw]，token 顺序为行优先 (py,px)。
     * 这一层最容易"搬错位置却仍然看起来合理"——pooled 对得上也可能掩盖不了它，
     * 所以直接比它的输出。 */
    {
        float patches[DIM * TOK];
        st = aicam_patch_embed(INPUT, H, W, PATCH, &patch_w, PATCH_B, patches);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            close_to(patches, EXPECT_PATCHES, DIM * TOK, 1e-5f, "patch embed");
        }
    }
    /* pooled 与位置编码无关这点不必测，但"两次同输入同输出"要测：
     * 实现里若混进了静态缓冲没清零，第二次就会变。 */
    {
        float again[DIM];
        st = aicam_vit_fwd(&net, INPUT, again, scratch, 1024u);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            CHECK(memcmp(again, pooled, sizeof pooled) == 0);
        }
    }

    /* 同一份网络换成另一张图，输出必须不同（防止 patch 搬错位置仍"看起来合理"） */
    {
        float alt[3 * H * W];
        float alt_out[DIM];
        for (i = 0; i < 3 * H * W; i++) {
            alt[i] = -INPUT[i];
        }
        st = aicam_vit_fwd(&net, alt, alt_out, scratch, 1024u);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            CHECK(memcmp(alt_out, pooled, sizeof pooled) != 0);
        }
    }

    /* 逐层指纹：不绑定时结果不变；绑定后每次同输入必须同指纹；换输入必须变。
     * 指纹是"差异定位到第几层"的唯一依据，正因如此它自己先要确定性。 */
    {
        uint64_t tr1[AICAM_TRACE_MAX];
        uint64_t tr2[AICAM_TRACE_MAX];
        float    out2[DIM];
        int      n = net.n_layers + 2;

        CHECK(n <= AICAM_TRACE_MAX);
        (void)memset(tr1, 0, sizeof tr1);
        (void)memset(tr2, 0, sizeof tr2);
        aicam_vit_trace_bind(&net, tr1, AICAM_TRACE_MAX);
        st = aicam_vit_fwd(&net, INPUT, out2, scratch, 1024u);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            CHECK(memcmp(out2, pooled, sizeof pooled) == 0);   /* 绑轨迹不改数值 */
            CHECK(tr1[0] != 0u);                                /* patch embed 已填 */
            CHECK(tr1[n - 1] != 0u);                            /* pooled 已填 */
        }
        st = aicam_vit_fwd(&net, INPUT, out2, scratch, 1024u);
        CHECK_EQ_INT(st, AICAM_OK);
        aicam_vit_trace_bind(&net, tr2, AICAM_TRACE_MAX);
        st = aicam_vit_fwd(&net, INPUT, out2, scratch, 1024u);        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            CHECK(memcmp(tr1, tr2, sizeof(uint64_t) * (size_t)n) == 0);
        }
        /* 只改通道顺序（R/B 对调）：patch embed 就会分叉，逐层全变 */
        {
            float swp[3 * H * W];
            for (i = 0; i < H * W; i++) {
                swp[i] = INPUT[2 * H * W + i];
                swp[H * W + i] = INPUT[H * W + i];
                swp[2 * H * W + i] = INPUT[i];
            }
            (void)memset(tr2, 0, sizeof tr2);
            st = aicam_vit_fwd(&net, swp, out2, scratch, 1024u);
            CHECK_EQ_INT(st, AICAM_OK);
            if (st == AICAM_OK) {
                CHECK(tr2[0] != tr1[0]);   /* 第 0 项就分叉 */
            }
        }
        aicam_vit_trace_bind(&net, NULL, 0);   /* 解绑，不影响后续断言 */
    }

    CHECK_SUMMARY("test_vit");
}
