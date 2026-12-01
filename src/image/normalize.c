/* image/normalize.c —— RGB888 → CHW 浮点（A-05） */
#include "image/normalize.h"

const aicam_norm AICAM_NORM_CLIP = {
    { 0.48145466f, 0.4578275f, 0.40821073f },
    { 0.26862954f, 0.26130258f, 0.27577711f }
};

const aicam_norm AICAM_NORM_IMAGENET = {
    { 0.485f, 0.456f, 0.406f },
    { 0.229f, 0.224f, 0.225f }
};

aicam_status aicam_normalize_chw(const uint8_t *rgb, int w, int h,
                                 const aicam_norm *n, float *chw)
{
    size_t hw;
    int    c;
    size_t i;

    if (rgb == NULL || n == NULL || chw == NULL) {
        return AICAM_ERR_ARG;
    }
    if (w <= 0 || h <= 0) {
        return AICAM_ERR_ARG;
    }
    for (c = 0; c < 3; c++) {
        if (!(n->std[c] > 0.0f)) { /* 同时挡住 NaN 与 0 */
            return AICAM_ERR_NUMERIC;
        }
    }

    hw = (size_t)w * (size_t)h;
    for (c = 0; c < 3; c++) {
        float *dst = chw + (size_t)c * hw;
        float  mean = n->mean[c];
        float  std = n->std[c];
        for (i = 0; i < hw; i++) {
            float t = (float)rgb[i * 3u + (size_t)c] * (1.0f / 255.0f);
            dst[i] = (t - mean) / std;
        }
    }
    return AICAM_OK;
}
