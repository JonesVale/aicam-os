/* judge/template.h —— 模板比对（A-10 前置）
 *
 * 判定层需要一个"量"：当前帧的特征向量与已冻结的参考特征之间的距离。
 * 距离越小越像，所以结论固定为"距离 >= 阈值 ⇒ NG"——不给调用方留"大于还是小于"
 * 的选择空间，避免同一份标准被两种方向实现成两个结论。
 *
 * 两种度量各有用途，选哪种要写进规则：
 *  - L2：欧氏距离，对"幅度整体偏移"敏感（亮度/曝光漂移会直接放大它）；
 *  - COSINE：1 - 余弦相似度，只对方向敏感，对整体缩放不敏感。
 * 两者都在 double 里累加，避免 0.6B 主干 768 维长向量被 f32 累加吃掉判据。
 */
#ifndef AICAM_JUDGE_TEMPLATE_H
#define AICAM_JUDGE_TEMPLATE_H

#include "common/base.h"
#include "common/err.h"

typedef enum {
    AICAM_METRIC_L2 = 0,
    AICAM_METRIC_COSINE = 1
} aicam_metric;

const char *aicam_metric_str(aicam_metric m);

/* 输入含 NaN/Inf 报 ERR_NUMERIC；余弦遇到零向量也报 ERR_NUMERIC（没有方向可言）。 */
aicam_status aicam_template_distance(aicam_metric m, const float *cur, const float *ref,
                                     int n, double *out);

#endif /* AICAM_JUDGE_TEMPLATE_H */
