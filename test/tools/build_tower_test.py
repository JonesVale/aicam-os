# 从 vit_golden.txt 生成 test/unit/test_vit.c，避免手工抄常量出错
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
src_txt = open(os.path.join(HERE, "vit_golden.txt"), "r", encoding="utf-8").read()

H = W = 4
P = 2
D, HEADS, MLP, LAYERS = 4, 2, 8, 2
TOK = (H // P) * (W // P)
SEQ = TOK + 1

nums = re.findall(r"^([A-Z0-9_]+) = \{([^}]*)\};$", src_txt, re.M)

arrays = []
for name, body in nums:
    vals = [v.strip() for v in body.replace("\n", " ").split(",") if v.strip()]
    rows = ",\n".join("    " + ", ".join(vals[i:i + D]) for i in range(0, len(vals), D))
    if name in ("PATCH_W",):   # 要挂到 tensor 上，不能是 const
        arrays.append("static float %s[%d] = {\n%s\n};" % (name, len(vals), rows))
    else:
        arrays.append("static const float %s[%d] = {\n%s\n};" % (name, len(vals), rows))

layer_rows = []
for i in range(LAYERS):
    layer_rows.append(
        "    { L%d_LN1_W, L%d_LN1_B, L%d_LN2_W, L%d_LN2_B, L%d_QKV_W, L%d_QKV_B, "
        "L%d_PROJ_W, L%d_PROJ_B, L%d_FC1_W, L%d_FC1_B, L%d_FC2_W, L%d_FC2_B }" % ((i,) * 12))

body = """/* test/unit/test_vit.c —— A-08 续：整塔端到端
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

CONSTANTS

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
LAYERS_TABLE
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
    printf("[%s] max|diff| = %.3e (tol %.0e)\\n", tag, (double)maxd, (double)tol);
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

    CHECK_SUMMARY("test_vit");
}
"""
body = body.replace("CONSTANTS", "\n".join(arrays)).replace("LAYERS_TABLE", ",\n".join(layer_rows))
open(os.path.join(HERE, "test_vit.c"), "w", encoding="utf-8").write(body)
print("written", len(body), "chars;", len(nums), "arrays")
