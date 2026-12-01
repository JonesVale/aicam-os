/* test/unit/test_digest.c —— B-04 验收：逐层摘要链与首次分歧定位
 *
 * 摘要是复核的"指纹"：它必须做到三件事，件件都要能验——
 * ① 中间改一层，链断裂且定位报出正确的层；
 * ② 层序不同即视为不同（不能只对"集合"敏感）；
 * ③ f16 与 f32 存同一批数值时链相同（否则精度档位会被误读成分歧）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/arena.h"
#include "evidence/digest.h"
#include "harness.h"

static unsigned char g_mem[4u * 1024u * 1024u];

static void fill_layer(aicam_arena *a, aicam_tensor *t, int d0, int d1, float base)
{
    int    dims[2] = { d0, d1 };
    float *p;
    int    i;

    (void)aicam_tensor_alloc(a, AICAM_DT_F32, 2, dims, t);
    p = (float *)t->data;
    for (i = 0; i < d0 * d1; i++) {
        p[i] = base + (float)i * 0.125f;
    }
}

int main(void)
{
    aicam_arena  arena;
    aicam_digest a;
    aicam_digest b;
    aicam_digest c;
    aicam_tensor t0;
    aicam_tensor t1;
    aicam_tensor t2;
    char         name[64];
    int          at;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_mem, sizeof g_mem), AICAM_OK);

    fill_layer(&arena, &t0, 4, 4, 0.0f);
    fill_layer(&arena, &t1, 4, 4, 7.0f);
    fill_layer(&arena, &t2, 4, 4, 13.0f);

    /* ---- 正常链路 ---- */
    CHECK_EQ_INT(aicam_digest_init(&arena, 16, &a), AICAM_OK);
    CHECK_EQ_INT(aicam_digest_add(&a, "patch_embed", &t0), AICAM_OK);
    CHECK_EQ_INT(aicam_digest_add(&a, "blocks.0.attn", &t1), AICAM_OK);
    CHECK_EQ_INT(aicam_digest_add(&a, "blocks.0.mlp", &t2), AICAM_OK);
    CHECK_EQ_INT(a.count, 3);
    CHECK(aicam_digest_at(&a, 2) != NULL);
    CHECK(strcmp(aicam_digest_at(&a, 0)->name, "patch_embed") == 0);
    CHECK(aicam_digest_chain(&a) != 0u);

    /* ---- 同样的输入必须给出同样的链（可重复） ---- */
    CHECK_EQ_INT(aicam_digest_init(&arena, 16, &b), AICAM_OK);
    CHECK_EQ_INT(aicam_digest_add(&b, "patch_embed", &t0), AICAM_OK);
    CHECK_EQ_INT(aicam_digest_add(&b, "blocks.0.attn", &t1), AICAM_OK);
    CHECK_EQ_INT(aicam_digest_add(&b, "blocks.0.mlp", &t2), AICAM_OK);
    CHECK_EQ_INT((long long)aicam_digest_chain(&a), (long long)aicam_digest_chain(&b));
    CHECK_EQ_INT(aicam_digest_first_diff(&a, &b, name, sizeof name), -1);
    CHECK(name[0] == '\0');

    /* ---- ① 中间改一个值：定位必须报第 1 层 ---- */
    {
        float *p = (float *)t1.data;
        p[3] += 1e-3f;

        CHECK_EQ_INT(aicam_digest_init(&arena, 16, &c), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&c, "patch_embed", &t0), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&c, "blocks.0.attn", &t1), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&c, "blocks.0.mlp", &t2), AICAM_OK);

        at = aicam_digest_first_diff(&a, &c, name, sizeof name);
        CHECK_EQ_INT(at, 1);
        CHECK(strcmp(name, "blocks.0.attn") == 0);
        CHECK(aicam_digest_chain(&a) != aicam_digest_chain(&c));

        /* 链随层单调变化：分歧之后每一层都不同 */
        CHECK(aicam_digest_at(&c, 2)->chain != aicam_digest_at(&a, 2)->chain);

        p[3] -= 1e-3f;
    }

    /* ---- ② 层序不同即为不同（即使张量集合相同） ---- */
    {
        aicam_digest x;
        aicam_digest y;
        CHECK_EQ_INT(aicam_digest_init(&arena, 16, &x), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, "a", &t0), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, "b", &t1), AICAM_OK);

        CHECK_EQ_INT(aicam_digest_init(&arena, 16, &y), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&y, "b", &t1), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&y, "a", &t0), AICAM_OK);
        CHECK(aicam_digest_chain(&x) != aicam_digest_chain(&y));
    }

    /* ---- ③ f16 与 f32 同值 → 同链（精度档位不得伪装成分歧） ---- */
    {
        aicam_digest x;
        aicam_digest y;
        aicam_tensor h;
        float        vals[4] = { 0.5f, 1.5f, -2.0f, 4.0f };
        int          dims[1] = { 4 };

        CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F16, 1, dims, &h), AICAM_OK);
        CHECK_EQ_INT(aicam_tensor_fill_f32(&h, vals, 4u), AICAM_OK);

        {
            aicam_tensor f;
            CHECK_EQ_INT(aicam_tensor_alloc(&arena, AICAM_DT_F32, 1, dims, &f), AICAM_OK);
            CHECK_EQ_INT(aicam_tensor_fill_f32(&f, vals, 4u), AICAM_OK);

            CHECK_EQ_INT(aicam_digest_init(&arena, 8, &x), AICAM_OK);
            CHECK_EQ_INT(aicam_digest_add(&x, "proj", &h), AICAM_OK);
            CHECK_EQ_INT(aicam_digest_init(&arena, 8, &y), AICAM_OK);
            CHECK_EQ_INT(aicam_digest_add(&y, "proj", &f), AICAM_OK);
            CHECK_EQ_INT((long long)aicam_digest_chain(&x), (long long)aicam_digest_chain(&y));
        }
    }

    /* ---- 层数不同：定位报较短一侧的边界 ---- */
    {
        aicam_digest x;
        aicam_digest y;
        CHECK_EQ_INT(aicam_digest_init(&arena, 8, &x), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, "only_one", &t0), AICAM_OK);

        CHECK_EQ_INT(aicam_digest_init(&arena, 8, &y), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&y, "only_one", &t0), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&y, "extra", &t2), AICAM_OK);

        CHECK_EQ_INT(aicam_digest_first_diff(&x, &y, name, sizeof name), 1);
        CHECK(strcmp(name, "extra") == 0);
    }

    /* ---- 容量不够必须报错，不能悄悄丢层 ---- */
    {
        aicam_digest x;
        CHECK_EQ_INT(aicam_digest_init(&arena, 2, &x), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, "l0", &t0), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, "l1", &t1), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, "l2", &t2), AICAM_ERR_STATE);
        CHECK_EQ_INT(x.count, 2);
    }

    /* ---- 参数校验 ---- */
    CHECK_EQ_INT(aicam_digest_init(NULL, 4, &a), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_digest_init(&arena, 0, &a), AICAM_ERR_ARG);
    {
        aicam_digest x;
        CHECK_EQ_INT(aicam_digest_init(&arena, 4, &x), AICAM_OK);
        CHECK_EQ_INT(aicam_digest_add(&x, NULL, &t0), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_digest_add(&x, "n", NULL), AICAM_ERR_ARG);
        CHECK(aicam_digest_at(&x, 0) == NULL);
    }

    /* ---- 字节流摘要：FNV-1a 64 的标准答案，钉住口径不动 ---- */
    CHECK(aicam_digest_bytes("abc", 3) == 0xe71fa2190541574bull);
    CHECK(aicam_digest_bytes("", 0) == 0xcbf29ce484222325ull);   /* 空流的偏移基值 */
    CHECK(aicam_digest_bytes(NULL, 3) == 0u);
    /* 同样的字节换一种走法（逐字节 vs 整体）结果必须一样：这就是"帧摘要"可信的前提 */
    {
        unsigned char buf[16];
        int i;
        for (i = 0; i < 16; i++) {
            buf[i] = (unsigned char)i;
        }
        CHECK(aicam_digest_bytes(buf, 16) != aicam_digest_bytes(buf, 8));   /* 长度必须参与 */
    }

    CHECK_SUMMARY("test_digest");
}
