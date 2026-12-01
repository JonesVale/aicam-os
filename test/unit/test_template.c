/* test/unit/test_template.c —— 模板比对的能手算用例
 *
 * 距离的定义只认两种，结论方向固定为"距离 >= 阈值 ⇒ NG"。这里把手算得出来的
 * 几个数钉死：一样的东西距离必须为 0；正交为 sqrt(2) 或余弦 1；整体乘 2 对余弦无影响。
 * 异常输入（NaN / 零向量）必须报错，不许悄悄返回 0（"距离 0"会被读成"完全一致"）。
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "judge/template.h"

int main(void)
{
    double d = -1.0;
    float  a[3] = { 1.0f, 2.0f, 3.0f };
    float  b[3] = { 1.0f, 2.0f, 3.0f };
    float  c[3] = { 2.0f, 4.0f, 6.0f };   /* 与 a 同方向、幅度 2 倍 */
    float  o[3] = { 0.0f, 0.0f, 0.0f };

    /* 完全一致：两种度量都给 0 */
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, a, b, 3, &d), AICAM_OK);
    CHECK(d == 0.0);
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_COSINE, a, b, 3, &d), AICAM_OK);
    CHECK(fabs(d) < 1e-15);

    /* 同方向、2 倍：L2 = |a| = sqrt(14)，余弦 = 0 */
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, a, c, 3, &d), AICAM_OK);
    CHECK(fabs(d - sqrt(14.0)) < 1e-12);
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_COSINE, a, c, 3, &d), AICAM_OK);
    CHECK(fabs(d) < 1e-15);

    /* 正交：L2 = sqrt(2)|a|，余弦 = 1 */
    {
        float x[2] = { 1.0f, 0.0f };
        float y[2] = { 0.0f, 1.0f };
        CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, x, y, 2, &d), AICAM_OK);
        CHECK(fabs(d - sqrt(2.0)) < 1e-12);
        CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_COSINE, x, y, 2, &d), AICAM_OK);
        CHECK(fabs(d - 1.0) < 1e-15);
    }

    /* 反向：余弦距离 2（1 - (-1)），这是余弦距离的上界 */
    {
        float x[2] = { 1.0f, 0.0f };
        float y[2] = { -1.0f, 0.0f };
        CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_COSINE, x, y, 2, &d), AICAM_OK);
        CHECK(fabs(d - 2.0) < 1e-15);
    }

    /* 异常：NaN 一律报错（否则 NaN 比较恒假，会被读成"合格"） */
    {
        float nan_v[2] = { 1.0f, NAN };
        float ok_v[2] = { 1.0f, 1.0f };
        CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, nan_v, ok_v, 2, &d),
                     AICAM_ERR_NUMERIC);
        CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_COSINE, nan_v, ok_v, 2, &d),
                     AICAM_ERR_NUMERIC);
        CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, ok_v, nan_v, 2, &d),
                     AICAM_ERR_NUMERIC);
    }
    /* 零向量：没有方向，余弦不可定义 */
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_COSINE, o, b, 3, &d), AICAM_ERR_NUMERIC);
    /* 零向量的 L2 是合法的：距离就是模长 */
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, o, b, 3, &d), AICAM_OK);
    CHECK(fabs(d - sqrt(14.0)) < 1e-12);

    /* 参数校验与度量名 */
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, NULL, b, 3, &d), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_template_distance(AICAM_METRIC_L2, a, b, 0, &d), AICAM_ERR_ARG);
    CHECK(strcmp(aicam_metric_str(AICAM_METRIC_L2), "l2") == 0);
    CHECK(strcmp(aicam_metric_str(AICAM_METRIC_COSINE), "cosine") == 0);

    CHECK_SUMMARY("test_template");
}
