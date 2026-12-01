/* test/unit/test_frame.c —— 公共通路（pipeline/frame.c）的回归钉子
 *
 * 这一层被 --features / --judge / --replay 共用，一旦它的参数（缩放顺序、归一化口径、
 * 模型尺寸）变了，三个子命令会一起变，而且不会有人察觉——所以这里钉的是"结果指纹"，
 * 不是"跑得通"。67fc45374d2099d6 是重构前后都一致的塔输出校验和。
 */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "host/arena.h"
#include "ingest/reader.h"
#include "kernel/weights.h"
#include "kernel/vit_load.h"
#include "pipeline/frame.h"

static AICAM_ALIGNED(64) unsigned char g_mem_a[4u * 1024u * 1024u];
static AICAM_ALIGNED(64) unsigned char g_mem_b[4u * 1024u * 1024u];

int main(void)
{
    aicam_arena   a;
    aicam_arena   b;
    uint8_t      *wbuf = NULL;
    size_t        wlen = 0;
    uint8_t      *jbuf = NULL;
    size_t        jlen = 0;
    aicam_weights w;
    aicam_vit     v;
    float         pooled_a[4];
    float         pooled_b[4];
    aicam_frame_io io;
    aicam_status  st;
    aicam_tensor  t;
    int           i;

    CHECK_EQ_INT(aicam_arena_init(&a, g_mem_a, sizeof g_mem_a), AICAM_OK);
    CHECK_EQ_INT(aicam_arena_init(&b, g_mem_b, sizeof g_mem_b), AICAM_OK);

    CHECK_EQ_INT(aicam_read_file_arena(&a, "test/data/tower_small.aicw", &wbuf, &wlen), AICAM_OK);
    CHECK_EQ_INT(aicam_weights_load(&a, wbuf, wlen, &w), AICAM_OK);
    CHECK_EQ_INT(aicam_vit_load_auto(&a, &w, &v, NULL), AICAM_OK);
    CHECK_EQ_INT(v.d_model, 4);
    CHECK_EQ_INT(v.w, 4);
    CHECK_EQ_INT(v.h, 4);
    CHECK_EQ_INT(v.n_layers, 2);

    CHECK_EQ_INT(aicam_read_file_arena(&a, "test/data/t420.jpg", &jbuf, &jlen), AICAM_OK);

    (void)memset(&io, 0, sizeof io);
    st = aicam_frame_features(&b, &b, &v, jbuf, jlen, pooled_a, &io);
    CHECK_EQ_INT(st, AICAM_OK);
    /* 帧尺寸是原始帧的，不是模型尺寸：报告里要能写出"这一帧 64x48" */
    CHECK_EQ_INT(io.img_w, 64);
    CHECK_EQ_INT(io.img_h, 48);
    /* CHW 是模型尺寸：缩放发生在归一化之前，且不可绕过 */
    CHECK_EQ_INT(io.chw_count, 48u);
    /* RGB 是解码后的原始像素，帧摘要按它算 */
    CHECK_EQ_INT(io.rgb_count, (size_t)3u * 64u * 48u);

    t.dt = AICAM_DT_F32;
    t.ndim = 1;
    t.dim[0] = 4;
    t.dim[1] = 0;
    t.dim[2] = 0;
    t.dim[3] = 0;
    t.count = 4u;
    t.data = pooled_a;
    CHECK(aicam_tensor_checksum(&t) == 0x0dc78a12e24ac690ull);

    /* 同输入两次必须逐位相同：通路里不许有未清的静态缓冲 */
    st = aicam_frame_features(&a, &a, &v, jbuf, jlen, pooled_b, NULL);
    CHECK_EQ_INT(st, AICAM_OK);
    for (i = 0; i < 4; i++) {
        CHECK(memcmp(&pooled_a[i], &pooled_b[i], sizeof(float)) == 0);
    }
    /* io 传 NULL 是合法用法：不关心中间结果时不该强制多切一块内存 */
    CHECK(memcmp(pooled_a, pooled_b, sizeof pooled_a) == 0);

    /* 参数校验：空 jpeg 字节不算一帧 */
    CHECK_EQ_INT(aicam_frame_features(&a, &a, &v, jbuf, 0u, pooled_a, NULL), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_frame_features(NULL, &a, &v, jbuf, jlen, pooled_a, NULL), AICAM_ERR_ARG);

    /* ROI（A-06）：
     * (a) 显式全帧 ROI 与"没有 ROI"必须逐位相同——否则等于给同一帧造出两种身份；
     * (b) 只裁左半帧时特征必须变，而帧摘要（rgb_count）仍是整帧，说明哈希口径没被改；
     * (c) 裁到半个像素以内要拒绝，不能悄悄扩成 1 像素。 */
    {
        aicam_roi full;
        aicam_roi half;
        aicam_roi sliver;
        aicam_frame_io io2;
        float         pooled_c[4];

        full.x = 0.0;
        full.y = 0.0;
        full.w = 1.0;
        full.h = 1.0;
        CHECK_EQ_INT(aicam_roi_is_full(&full), 1);
        (void)memset(&io2, 0, sizeof io2);
        st = aicam_frame_features_roi(&b, &b, &v, jbuf, jlen, &full, pooled_c, &io2);
        CHECK_EQ_INT(st, AICAM_OK);
        CHECK(memcmp(pooled_c, pooled_a, sizeof pooled_a) == 0);
        CHECK_EQ_INT(io2.rgb_count, (size_t)3u * 64u * 48u);

        half.x = 0.0;
        half.y = 0.0;
        half.w = 0.5;
        half.h = 1.0;
        CHECK_EQ_INT(aicam_roi_is_full(&half), 0);
        st = aicam_frame_features_roi(&b, &b, &v, jbuf, jlen, &half, pooled_c, &io2);
        CHECK_EQ_INT(st, AICAM_OK);
        CHECK(memcmp(pooled_c, pooled_a, sizeof pooled_a) != 0);
        /* 帧摘要是"来的是哪一帧"，不能因为只看半帧就换一个哈希 */
        CHECK_EQ_INT(io2.rgb_count, (size_t)3u * 64u * 48u);
        CHECK_EQ_INT(io2.img_w, 64);

        sliver.x = 0.0;
        sliver.y = 0.0;
        sliver.w = 0.0001;   /* 64 像素宽下不足半个像素 */
        sliver.h = 0.0001;
        st = aicam_frame_features_roi(&b, &b, &v, jbuf, jlen, &sliver, pooled_c, &io2);
        CHECK_EQ_INT(st, AICAM_ERR_ARG);
    }

    CHECK_SUMMARY("test_frame");
}
