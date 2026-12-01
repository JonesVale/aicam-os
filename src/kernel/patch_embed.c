/* kernel/patch_embed.c —— 参考实现（A-08） */
#include "kernel/patch_embed.h"

aicam_status aicam_patch_embed(const float *chw, int h, int w, int patch,
                               const aicam_tensor *weights, const float *bias,
                               float *out)
{
    int dim;
    int gh;
    int gw;
    int fold;
    int py;
    int px;
    int d;

    if (chw == NULL || weights == NULL || out == NULL) {
        return AICAM_ERR_ARG;
    }
    if (h <= 0 || w <= 0 || patch <= 0) {
        return AICAM_ERR_ARG;
    }
    if ((h % patch) != 0 || (w % patch) != 0) {
        return AICAM_ERR_ARG;   /* 不做 padding，尺寸不整就明确拒绝 */
    }
    if (weights->ndim != 2) {
        return AICAM_ERR_ARG;
    }
    dim = weights->dim[0];
    fold = 3 * patch * patch;
    if (weights->dim[1] != fold) {
        return AICAM_ERR_ARG;
    }
    if (weights->count != (size_t)dim * (size_t)fold) {
        return AICAM_ERR_STATE;
    }

    gh = h / patch;
    gw = w / patch;

    for (d = 0; d < dim; d++) {
        const size_t wbase = (size_t)d * (size_t)fold;
        for (py = 0; py < gh; py++) {
            for (px = 0; px < gw; px++) {
                float acc = (bias != NULL) ? bias[d] : 0.0f;
                int   c;
                /* 累加次序固定：通道 → dy → dx，与权重内存顺序一致 */
                for (c = 0; c < 3; c++) {
                    const float *plane = chw + (size_t)c * (size_t)h * (size_t)w;
                    int          dy;
                    for (dy = 0; dy < patch; dy++) {
                        const float *row = plane + (size_t)(py * patch + dy) * (size_t)w
                                         + (size_t)(px * patch);
                        size_t       wrow = wbase + (size_t)c * (size_t)(patch * patch)
                                          + (size_t)dy * (size_t)patch;
                        int dx;
                        for (dx = 0; dx < patch; dx++) {
                            acc += aicam_tensor_get_f32(weights, wrow + (size_t)dx) * row[dx];
                        }
                    }
                }
                out[(size_t)d * (size_t)(gh * gw) + (size_t)(py * gw + px)] = acc;
            }
        }
    }
    return AICAM_OK;
}
