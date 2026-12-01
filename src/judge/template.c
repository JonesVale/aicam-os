/* judge/template.c —— 模板比对（A-10 前置） */
#include "judge/template.h"

#include <math.h>

const char *aicam_metric_str(aicam_metric m)
{
    return (m == AICAM_METRIC_COSINE) ? "cosine" : "l2";
}

aicam_status aicam_template_distance(aicam_metric m, const float *cur, const float *ref,
                                     int n, double *out)
{
    double acc = 0.0;
    double na = 0.0;
    double nb = 0.0;
    int    i;

    if (cur == NULL || ref == NULL || out == NULL || n <= 0) {
        return AICAM_ERR_ARG;
    }
    for (i = 0; i < n; i++) {
        double a = (double)cur[i];
        double b = (double)ref[i];
        if (isnan(a) || isnan(b) || isinf(a) || isinf(b)) {
            return AICAM_ERR_NUMERIC;
        }
        if (m == AICAM_METRIC_COSINE) {
            acc += a * b;
            na += a * a;
            nb += b * b;
        } else {
            double d = a - b;
            acc += d * d;
        }
    }
    if (m == AICAM_METRIC_COSINE) {
        double denom;
        if (na <= 0.0 || nb <= 0.0) {
            return AICAM_ERR_NUMERIC;   /* 零向量没有方向 */
        }
        denom = sqrt(na) * sqrt(nb);
        acc /= denom;
        /* 数值上可能落到 [-1,1] 之外一点点，钳回去，不产出负距离 */
        if (acc > 1.0) {
            acc = 1.0;
        }
        if (acc < -1.0) {
            acc = -1.0;
        }
        *out = 1.0 - acc;
        return AICAM_OK;
    }
    *out = sqrt(acc);
    return AICAM_OK;
}
