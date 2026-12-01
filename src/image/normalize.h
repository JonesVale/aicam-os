/* image/normalize.h —— 归一化（A-05）
 *
 * 输入是 RGB888 交织，输出是 CHW 平面浮点。变化只有两步：除以 255、按均值方差归一。
 * 之所以固定成"先除 255 再归一"，是因为训练侧多数实现如此；如果训练侧直接用
 * mean=127.5/255 的等价形式，数值差别在 1e-7 量级，不影响 1e-3 的逐层判据，
 * 但顺序必须写死，避免以后有人"顺手优化"成一次乘加。
 *
 * 累计顺序固定、无 FMA（见 build/flags.mk），同一二进制在任何 x86-64 上同值。
 */
#ifndef AICAM_IMAGE_NORMALIZE_H
#define AICAM_IMAGE_NORMALIZE_H

#include "common/base.h"
#include "common/err.h"

typedef struct {
    float mean[3];
    float std[3];
} aicam_norm;

/* 常用口径：ImageNet 与 CLIP 各自一套。用哪一个由模型规范决定，不在这里猜。 */
extern const aicam_norm AICAM_NORM_CLIP;
extern const aicam_norm AICAM_NORM_IMAGENET;

aicam_status aicam_normalize_chw(const uint8_t *rgb, int w, int h,
                                 const aicam_norm *n, float *chw);

#endif /* AICAM_IMAGE_NORMALIZE_H */
