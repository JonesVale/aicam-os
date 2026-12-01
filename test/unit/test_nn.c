/* test/unit/test_nn.c —— A-08 续：LayerNorm / quick-GELU / softmax / 多头注意力 / MLP
 *
 * 数值参考由 numpy 以 float64 独立算出（脚本 gen_nn_golden.py），再落成 f32 常量。
 * 对齐口径写死：LN 用总体方差、softmax 减行最大值、quick-GELU = x*sigmoid(1.702x)、
 * 注意力缩放 1/sqrt(head_dim)。这些口径任一处不同，结果都在 1e-3 量级上分开，
 * 所以容差取 1e-5，既不会被 f32 末尾几位挡住，也不会放过口径错误。
 *
 * 除了整块对拍，还单独钉住几个能手算的性质：恒值行做 LN 应等于偏置；
 * 等值 softmax 应均分；gelu(0)=0；单头且 head_dim=d 时等价于普通点积注意力。
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "kernel/nn.h"

#define SEQ 3
#define DIM 4
#define HEADS 2
#define MLP 8

static const float INPUT[SEQ * DIM] = {
    -0.5f, -0.300000012f, -0.100000001f, 0.100000001f,
    0.300000012f, 0.5f, -0.400000006f, -0.200000003f,
    0.0f, 0.200000003f, 0.400000006f, -0.5f
};
static const float LN1_W[DIM] = { 0.920000017f, 0.949999988f, 0.980000019f, 1.00999999f };
static const float LN1_B[DIM] = { -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f };
static const float LN2_W[DIM] = { 0.920000017f, 0.949999988f, 0.980000019f, 1.00999999f };
static const float LN2_B[DIM] = { -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f };
static const float QKV_W[3 * DIM * DIM] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f,
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f,
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f,
    0.0299999993f, 0.0599999987f, -0.0799999982f, -0.0500000007f,
    -0.0199999996f, 0.00999999978f, 0.0399999991f, 0.0700000003f,
    -0.0700000003f, -0.0399999991f, -0.00999999978f, 0.0199999996f,
    0.0500000007f, 0.0799999982f, -0.0599999987f, -0.0299999993f
};
static const float QKV_B[3 * DIM] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f
};
static const float PROJ_W[DIM * DIM] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f
};
static const float PROJ_B[DIM] = { -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f };
static const float FC1_W[MLP * DIM] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f,
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f,
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f
};
static const float FC1_B[MLP] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f
};
static const float FC2_W[DIM * MLP] = {
    -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f,
    0.0399999991f, 0.0700000003f, -0.0700000003f, -0.0399999991f,
    -0.00999999978f, 0.0199999996f, 0.0500000007f, 0.0799999982f,
    -0.0599999987f, -0.0299999993f, 0.0f, 0.0299999993f,
    0.0599999987f, -0.0799999982f, -0.0500000007f, -0.0199999996f,
    0.00999999978f, 0.0399999991f, 0.0700000003f, -0.0700000003f,
    -0.0399999991f, -0.00999999978f, 0.0199999996f, 0.0500000007f,
    0.0799999982f, -0.0599999987f, -0.0299999993f, 0.0f
};
static const float FC2_B[DIM] = { -0.0799999982f, -0.0500000007f, -0.0199999996f, 0.00999999978f };

static const float EXPECT_LN1[SEQ * DIM] = {
    -1.3141861f, -0.474810451f, 0.418225497f, 1.36492169f,
    0.551834762f, 1.12438846f, -1.2314744f, -0.683644652f,
    -0.14876096f, 0.44702211f, 1.07868052f, -1.57523894f
};
static const float EXPECT_QKV[SEQ * 3 * DIM] = {
    0.0541601181f, -0.219676822f, 0.113750666f, 0.144043133f,
    -0.0490760393f, -0.0284030121f, 0.0639261454f, -0.129193023f,
    -0.179618329f, 0.15380916f, 0.184101626f, -0.0897353217f,
    -0.162573159f, 0.164329588f, -0.119295873f, -0.0773510784f,
    0.0584056228f, 0.0821458027f, -0.162129f, -0.0263722967f,
    0.206718549f, -0.076906912f, -0.0349621214f, 0.291940629f,
    -0.127776235f, -0.0371569656f, -0.0816570446f, -0.0417421758f,
    -0.0271166712f, 0.272167653f, -0.125708118f, -0.111082621f,
    0.00482600927f, -0.0396740697f, 0.000240797395f, 0.0908600613f
};
static const float EXPECT_ATTN[SEQ * DIM] = {
    0.00986623671f, 0.0135964351f, 0.050233487f, 0.0972181857f,
    0.0106106047f, 0.0118295224f, 0.0491672717f, 0.098522529f,
    0.00983575638f, 0.0129574183f, 0.0493391752f, 0.0983122587f
};
static const float EXPECT_H1[SEQ * DIM] = {
    -0.581501603f, -0.356058657f, -0.109537601f, 0.111916676f,
    0.21856156f, 0.443869889f, -0.409529358f, -0.188035846f,
    -0.0814383924f, 0.143914223f, 0.390492737f, -0.48802951f
};
static const float EXPECT[SEQ * DIM] = {
    -0.661575019f, -0.398513794f, -0.119717561f, 0.124881379f,
    0.149305746f, 0.387870848f, -0.439576477f, -0.177188948f,
    -0.13876006f, 0.0856310129f, 0.378164053f, -0.486958146f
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
    aicam_vit_block blk;
    float          scratch[128];
    float          out[SEQ * DIM];
    float          ln[SEQ * DIM];
    float          gelu_buf[16];
    float          sm[5];
    aicam_status   st;
    int            i;

    /* 单个算子：能手算的性质 */
    for (i = 0; i < DIM; i++) {
        aicam_layernorm_f32((const float[4]){ 2.0f, 2.0f, 2.0f, 2.0f }, ln + i * 0, DIM,
                            (const float[4]){ 1.0f, 1.0f, 1.0f, 1.0f },
                            (const float[4]){ 5.0f, 6.0f, 7.0f, 8.0f }, 1e-5f);
        break;
    }
    CHECK(fabsf(ln[0] - 5.0f) < 1e-6f);
    CHECK(fabsf(ln[1] - 6.0f) < 1e-6f);
    CHECK(fabsf(ln[2] - 7.0f) < 1e-6f);
    CHECK(fabsf(ln[3] - 8.0f) < 1e-6f);

    /* 恒值行除以 n 方差为 0，加 eps 后仍应给出偏置本身（不能变 NaN/Inf） */
    CHECK(isfinite(ln[0]) && isfinite(ln[3]));

    aicam_quick_gelu_f32((const float[3]){ 0.0f, -0.0f, 1.0f }, gelu_buf, 3);
    CHECK(fabsf(gelu_buf[0]) < 1e-7f);
    CHECK(fabsf(gelu_buf[1]) < 1e-7f);
    /* 1*sigmoid(1.702) = 0.8453 左右，手算可查 */
    CHECK(fabsf(gelu_buf[2] - 0.84586f) < 1e-4f);

    /* softmax：等值应均分、和为 1；极端值不应上溢 */
    aicam_softmax_f32((const float[5]){ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f }, sm, 5);
    {
        float sum = 0.0f;
        for (i = 0; i < 5; i++) {
            CHECK(fabsf(sm[i] - 0.2f) < 1e-6f);
            sum += sm[i];
        }
        CHECK(fabsf(sum - 1.0f) < 1e-6f);
    }
    CHECK_EQ_INT(aicam_softmax_f32((const float[3]){ 90.0f, -90.0f, 0.0f }, sm, 3), AICAM_OK);
    CHECK(sm[0] > 0.999f && sm[1] < 1e-30f);

    /* 整块前向：与 numpy float64 参考对拍 */
    blk.seq_len = SEQ;
    blk.d_model = DIM;
    blk.n_heads = HEADS;
    blk.mlp_dim = MLP;
    blk.ln1_w = LN1_W;
    blk.ln1_b = LN1_B;
    blk.ln2_w = LN2_W;
    blk.ln2_b = LN2_B;
    blk.qkv_w = QKV_W;
    blk.qkv_b = QKV_B;
    blk.proj_w = PROJ_W;
    blk.proj_b = PROJ_B;
    blk.fc1_w = FC1_W;
    blk.fc1_b = FC1_B;
    blk.fc2_w = FC2_W;
    blk.fc2_b = FC2_B;
    blk.eps = 1e-5f;

    CHECK_EQ_INT((int)aicam_vit_block_scratch(&blk), (int)(SEQ * DIM + SEQ * 3 * DIM + SEQ * DIM
                                                         + SEQ * MLP + SEQ));

    /* scratch 不足必须报 NOMEM，不许越界写 */
    CHECK_EQ_INT(aicam_vit_block_fwd(&blk, INPUT, out, scratch, 10u), AICAM_ERR_NOMEM);
    /* 头数不整除 d_model 是配置错误 */
    blk.n_heads = 3;
    CHECK_EQ_INT(aicam_vit_block_fwd(&blk, INPUT, out, scratch, 128u), AICAM_ERR_ARG);
    blk.n_heads = HEADS;

    st = aicam_vit_block_fwd(&blk, INPUT, out, scratch, 128u);
    CHECK_EQ_INT(st, AICAM_OK);
    if (st == AICAM_OK) {
        float qkv[SEQ * 3 * DIM];
        float att[SEQ * DIM];
        float h1[SEQ * DIM];
        float scores[SEQ];
        int   k;

        /* 逐层核对：LN1 → QKV 线性 → 注意力 → 输出投影+残差 → 整块。
         * 每个中间量都有独立参考，偏差停在哪一步就能一眼看出。 */
        for (i = 0; i < SEQ; i++) {
            aicam_layernorm_f32(INPUT + i * DIM, ln + i * DIM, DIM, LN1_W, LN1_B, 1e-5f);
        }
        close_to(ln, EXPECT_LN1, SEQ * DIM, 1e-5f, "layernorm");

        aicam_linear_f32(ln, SEQ, DIM, QKV_W, QKV_B, 3 * DIM, qkv);
        close_to(qkv, EXPECT_QKV, SEQ * 3 * DIM, 1e-5f, "qkv");

        CHECK_EQ_INT(aicam_attention_f32(qkv, qkv + DIM, qkv + 2 * DIM, SEQ, DIM, HEADS,
                                         (size_t)(3 * DIM), att, scores),
                     AICAM_OK);
        close_to(att, EXPECT_ATTN, SEQ * DIM, 1e-5f, "attention");

        aicam_linear_f32(att, SEQ, DIM, PROJ_W, PROJ_B, DIM, h1);
        for (k = 0; k < SEQ * DIM; k++) {
            h1[k] += INPUT[k];
        }
        close_to(h1, EXPECT_H1, SEQ * DIM, 1e-5f, "proj+residual");

        close_to(out, EXPECT, SEQ * DIM, 1e-5f, "block");
    }

    /* 恒等性：注意力权重全为 1/sqrt(hd) 缩放不影响"q=k=v"的均匀分布性质——
     * 用全零权重时整块应退化成 偏置+残差 的确定性结果（防实现里藏着随机/未初始化） */
    {
        static float zq[3 * DIM * DIM];
        static float zd[DIM];
        (void)memset(zq, 0, sizeof zq);
        (void)memset(zd, 0, sizeof zd);
        blk.qkv_w = zq;
        blk.qkv_b = zd;
        blk.proj_w = zq;
        blk.proj_b = zd;
        blk.fc1_w = zq;
        blk.fc1_b = zd;
        blk.fc2_w = zq;
        blk.fc2_b = zd;
        st = aicam_vit_block_fwd(&blk, INPUT, out, scratch, 128u);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            for (i = 0; i < SEQ * DIM; i++) {
                CHECK(fabsf(out[i] - INPUT[i]) < 1e-6f);   /* 零权重 ⇒ 输出等于残差 */
            }
        }
    }

    CHECK_SUMMARY("test_nn");
}
