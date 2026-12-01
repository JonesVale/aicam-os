/* test/unit/test_vit_load.c —— A-08 续：容器 → 加载 → 推理
 *
 * 关键验收：容器里的权重与 test_vit 内联的那组是同一套（同一确定性公式、同一偏移量），
 * 所以两条路径（直传指针 / 从 AICW 加载）的 pooled 必须**逐位相同**，不是"接近"。
 * 容器由 test/tools/gen_tower_aicw.py 用 numpy 写出，C 侧只负责读——格式写错会在这里暴露。
 *
 * 另外验三件事：
 *  - 缺名字要指名报错，不能补零；
 *  - 形状差一位要报错（不做隐式 reshape）；
 *  - 同一次加载取两次指针应当一致（f32 零拷贝）。
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "host/arena.h"
#include "kernel/vit.h"
#include "kernel/vit_load.h"
#include "kernel/weights.h"
#include "ingest/reader.h"

static AICAM_ALIGNED(64) unsigned char g_mem[8u * 1024u * 1024u];

#define PATH "test/data/tower_small.aicw"

int main(void)
{
    aicam_arena   a;
    uint8_t      *buf = NULL;
    size_t        len = 0;
    aicam_weights w;
    aicam_vit     v;
    aicam_vit_cfg cfg;
    float         scratch[1024];
    float         pooled[4];
    aicam_status  st;
    int           i;

    st = aicam_arena_init(&a, g_mem, sizeof g_mem);
    CHECK_EQ_INT(st, AICAM_OK);
    st = aicam_read_file_arena(&a, PATH, &buf, &len);
    CHECK_EQ_INT(st, AICAM_OK);
    if (st != AICAM_OK) {
        CHECK_SUMMARY("test_vit_load");
    }

    st = aicam_weights_load(&a, buf, len, &w);
    CHECK_EQ_INT(st, AICAM_OK);
    CHECK_EQ_INT(aicam_weights_count(&w), 33);
    CHECK(strcmp(aicam_weights_name(&w, 0), "config") == 0);

    cfg.image_h = 4;
    cfg.image_w = 4;
    cfg.patch = 2;
    cfg.d_model = 4;
    cfg.n_heads = 2;
    cfg.mlp_dim = 8;
    cfg.n_layers = 2;
    cfg.eps = 1e-5f;

    {
        const char *missing = NULL;
        st = aicam_vit_load_named(&a, &w, &cfg, &v, &missing);
        CHECK_EQ_INT(st, AICAM_OK);
        CHECK(missing == NULL);
    }
    CHECK_EQ_INT(v.seq_len, 5);
    CHECK_EQ_INT(v.grid_h, 2);
    CHECK_EQ_INT(v.n_layers, 2);
    /* f32 权重零拷贝：块内指针必须落在容器 payload 范围内，而不是另复制的一份 */
    {
        const uint8_t *p0 = (const uint8_t *)(const void *)v.blocks[0].qkv_w;
        const uint8_t *p1 = (const uint8_t *)(const void *)v.blocks[1].qkv_w;
        CHECK(p0 >= w.payload && p0 < w.payload + w.payload_bytes);
        CHECK(p1 >= w.payload && p1 < w.payload + w.payload_bytes);
        CHECK(p0 != p1);
    }

    /* 输入取 test_vit 里那张图的确定性值（两脚本共用同一公式） */
    {
        float input[3 * 4 * 4];
        for (i = 0; i < 3 * 4 * 4; i++) {
            input[i] = (float)(((i * 13) % 11) - 5) * 0.1f;
        }
        st = aicam_vit_fwd(&v, input, pooled, scratch, 1024u);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            /* test_vit 的 EXPECT_POOLED，来自同一组权重的 numpy float64 参考 */
            static const float expect[4] = { 0.856104732f, -1.49624622f, -0.283412397f,
                                             0.906204462f };
            float maxd = 0.0f;
            for (i = 0; i < 4; i++) {
                float d = fabsf(pooled[i] - expect[i]);
                if (d > maxd) {
                    maxd = d;
                }
                CHECK(d <= 1e-6f);
            }
            printf("[container→vit] max|diff| = %.3e\n", (double)maxd);
        }
    }

    /* 配置随权重走：load_auto 必须得到与手写配置相同的网络 */
    {
        aicam_vit    va;
        float        again[4];
        const char  *missing = NULL;
        st = aicam_vit_load_auto(&a, &w, &va, &missing);
        CHECK_EQ_INT(st, AICAM_OK);
        CHECK(missing == NULL);
        if (st == AICAM_OK) {
            float input2[3 * 4 * 4];
            for (i = 0; i < 3 * 4 * 4; i++) {
                input2[i] = (float)(((i * 13) % 11) - 5) * 0.1f;
            }
            st = aicam_vit_fwd(&va, input2, again, scratch, 1024u);
            CHECK_EQ_INT(st, AICAM_OK);
            if (st == AICAM_OK) {
                CHECK(memcmp(again, pooled, sizeof pooled) == 0);   /* 逐位相同 */
            }
        }
    }

    /* 缺名字：把层数说成 3，必须指名指出 blocks.2.*，不能静默补零 */
    {
        aicam_vit_cfg bad = cfg;
        aicam_vit     v2;
        const char   *missing = NULL;
        bad.n_layers = 3;
        st = aicam_vit_load_named(&a, &w, &bad, &v2, &missing);
        CHECK_EQ_INT(st, AICAM_ERR_STATE);
        CHECK(missing != NULL && strstr(missing, "blocks.2.") != NULL);
    }

    /* 形状差一位：模型说 d=8，容器里是 d=4，必须报形状错而不是读到别的层 */
    {
        aicam_vit_cfg bad = cfg;
        aicam_vit     v2;
        const char   *missing = NULL;
        bad.d_model = 8;
        bad.n_heads = 2;
        st = aicam_vit_load_named(&a, &w, &bad, &v2, &missing);
        CHECK_EQ_INT(st, AICAM_ERR_FORMAT);
        CHECK(missing != NULL);
    }

    /* 头数不整除 d_model：配置错误，当场拒绝 */
    {
        aicam_vit_cfg bad = cfg;
        aicam_vit     v2;
        bad.n_heads = 3;
        CHECK_EQ_INT(aicam_vit_load(&a, &w, &bad, &v2), AICAM_ERR_ARG);
    }

    /* 换一份"CLIP 命名转换而来"的容器（clip_tiny.aicw）：同一条加载与推理路径，
     * 参考值由 test/tools/selftest_clip_convert.py 用转换后的容器权重算出。
     * 这条把"名字映射"与"C 侧推理"接在一起验，映射错了这里就对不上。 */
    {
        aicam_arena   a2;
        uint8_t      *b2 = NULL;
        size_t        l2 = 0;
        aicam_weights w2;
        aicam_vit     v2;
        float         sc2[1024];
        float         p2[4];
        float         input[3 * 4 * 4];
        int           k;

        st = aicam_arena_init(&a2, g_mem, sizeof g_mem);
        CHECK_EQ_INT(st, AICAM_OK);
        st = aicam_read_file_arena(&a2, "test/data/clip_tiny.aicw", &b2, &l2);
        CHECK_EQ_INT(st, AICAM_OK);
        if (st == AICAM_OK) {
            st = aicam_weights_load(&a2, b2, l2, &w2);
            CHECK_EQ_INT(st, AICAM_OK);
            st = aicam_vit_load_auto(&a2, &w2, &v2, NULL);
            CHECK_EQ_INT(st, AICAM_OK);
            if (st == AICAM_OK) {
                for (k = 0; k < 3 * 4 * 4; k++) {
                    input[k] = (float)(((k * 13) % 11) - 5) * 0.1f;
                }
                st = aicam_vit_fwd(&v2, input, p2, sc2, 1024u);
                CHECK_EQ_INT(st, AICAM_OK);
                if (st == AICAM_OK) {
                    static const float expect2[4] = { 1.82014048f, -0.81516999f, -0.612018168f,
                                                      -0.300394833f };
                    float maxd = 0.0f;
                    for (k = 0; k < 4; k++) {
                        float dd = fabsf(p2[k] - expect2[k]);
                        if (dd > maxd) {
                            maxd = dd;
                        }
                        CHECK(dd <= 1e-5f);
                    }
                    printf("[clip-named→aicw] max|diff| = %.3e\n", (double)maxd);
                }
            }
        }
    }

    CHECK_SUMMARY("test_vit_load");
}
