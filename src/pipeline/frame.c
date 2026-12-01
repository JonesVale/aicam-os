/* pipeline/frame.c —— 一帧到特征（A-03…A-08 的公共通路） */
#include "pipeline/frame.h"

#include <string.h>

#include "host/clock.h"
#include "image/image.h"
#include "image/normalize.h"
#include "image/resize.h"

aicam_status aicam_frame_features_roi(aicam_arena *frames, aicam_arena *acts,
                                       const aicam_vit *v, const uint8_t *jpeg, size_t jlen,
                                       const aicam_roi *roi, float *pooled,
                                       aicam_frame_io *io)
{
    aicam_status st;
    uint8_t     *rgb = NULL;
    int          wi = 0;
    int          hi = 0;
    const uint8_t *src;
    int          sw;
    int          sh;
    uint8_t     *small;
    float       *chw;
    float       *scratch;
    size_t       need;
    size_t       pixels;
    aicam_ns     t_dec0;
    aicam_ns     t_dec1;
    aicam_ns     t_prep1;
    aicam_ns     t_fwd1;

    if (frames == NULL || acts == NULL || v == NULL || jpeg == NULL || pooled == NULL
        || jlen == 0u) {
        return AICAM_ERR_ARG;
    }

    t_dec0 = aicam_now_ns();
    st = aicam_image_decode_rgb(frames, jpeg, jlen, &rgb, &wi, &hi);
    t_dec1 = aicam_now_ns();
    if (st != AICAM_OK) {
        return st;
    }

    src = rgb;
    sw = wi;
    sh = hi;
    if (roi != NULL && !aicam_roi_is_full(roi)) {
        int      x0;
        int      y0;
        int      x1;
        int      y1;
        int      y;
        uint8_t *crop;

        st = aicam_roi_rect(roi, wi, hi, &x0, &y0, &x1, &y1);
        if (st != AICAM_OK) {
            return st;   /* 坐标含糊时宁可不判 */
        }
        crop = (uint8_t *)aicam_arena_alloc(frames, (size_t)(x1 - x0) * (size_t)(y1 - y0) * 3u,
                                            64u);
        if (crop == NULL) {
            return AICAM_ERR_NOMEM;
        }
        for (y = y0; y < y1; y++) {
            (void)memcpy(crop + (size_t)(y - y0) * (size_t)(x1 - x0) * 3u,
                         rgb + ((size_t)y * (size_t)wi + (size_t)x0) * 3u,
                         (size_t)(x1 - x0) * 3u);
        }
        src = crop;
        sw = x1 - x0;
        sh = y1 - y0;
    }

    pixels = (size_t)v->w * (size_t)v->h;
    small = (uint8_t *)aicam_arena_alloc(frames, pixels * 3u, 64u);
    chw = (float *)aicam_arena_alloc(frames, pixels * 3u * sizeof(float), 64u);
    if (small == NULL || chw == NULL) {
        return AICAM_ERR_NOMEM;
    }
    /* 缩放到模型尺寸：模型尺寸就是判定口径的一部分，不能按输入帧自适应 */
    st = aicam_resize_bilinear(src, sw, sh, sw, small, v->w, v->h, v->w);
    if (st == AICAM_OK) {
        st = aicam_normalize_chw(small, v->w, v->h, &AICAM_NORM_CLIP, chw);
    }
    t_prep1 = aicam_now_ns();
    if (st != AICAM_OK) {
        return st;
    }

    need = aicam_vit_scratch(v);
    scratch = (float *)aicam_arena_alloc(acts, need * sizeof(float), 64u);
    if (scratch == NULL) {
        return AICAM_ERR_NOMEM;
    }
    st = aicam_vit_fwd(v, chw, pooled, scratch, need);
    t_fwd1 = aicam_now_ns();
    if (st != AICAM_OK) {
        return st;
    }
    if (io != NULL) {
        /* rgb/rgb_count 仍是**整帧**：帧摘要是"来的是哪一帧"的标识，
         * 不能因为这次只看其中一块区域就换一个哈希，否则同一帧在不同条款下会有不同身份。 */
        io->img_w = wi;
        io->img_h = hi;
        io->rgb = rgb;
        io->rgb_count = (size_t)3u * (size_t)hi * (size_t)wi;
        io->chw = chw;
        io->chw_count = pixels * 3u;
        io->ms_decode = aicam_ns_to_ms(t_dec1 - t_dec0);
        io->ms_prep = aicam_ns_to_ms(t_prep1 - t_dec1);
        io->ms_forward = aicam_ns_to_ms(t_fwd1 - t_prep1);
    }
    return AICAM_OK;
}

aicam_status aicam_frame_features(aicam_arena *frames, aicam_arena *acts,
                                  const aicam_vit *v, const uint8_t *jpeg, size_t jlen,
                                  float *pooled, aicam_frame_io *io)
{
    return aicam_frame_features_roi(frames, acts, v, jpeg, jlen, NULL, pooled, io);
}
