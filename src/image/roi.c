/* image/roi.c —— A-06：归一化 ROI → 像素矩形 */
#include "image/roi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AICAM_ROI_EPS 1e-9

aicam_status aicam_roi_parse(const char *text, aicam_roi *out)
{
    double      v[4];
    const char *p;
    int         i;

    if (text == NULL || out == NULL) {
        return AICAM_ERR_ARG;
    }
    p = text;
    for (i = 0; i < 4; i++) {
        char *end = NULL;
        v[i] = strtod(p, &end);
        if (end == p || !isfinite(v[i])) {
            return AICAM_ERR_ARG;
        }
        p = end;
        if (i < 3) {
            while (*p == ' ') {
                p++;
            }
            if (*p != ',') {
                return AICAM_ERR_ARG;   /* 少一个分隔符：不当成坐标 */
            }
            p++;
        }
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '\0') {
        return AICAM_ERR_ARG;           /* 尾随垃圾：例如 "0,0,1,1,2" */
    }
    if (v[0] < -AICAM_ROI_EPS || v[1] < -AICAM_ROI_EPS || v[0] > 1.0 + AICAM_ROI_EPS
        || v[1] > 1.0 + AICAM_ROI_EPS || v[2] <= 0.0 || v[3] <= 0.0
        || v[0] + v[2] > 1.0 + AICAM_ROI_EPS || v[1] + v[3] > 1.0 + AICAM_ROI_EPS) {
        return AICAM_ERR_ARG;
    }
    out->x = (v[0] < 0.0) ? 0.0 : v[0];
    out->y = (v[1] < 0.0) ? 0.0 : v[1];
    out->w = (v[2] > 1.0 - out->x) ? (1.0 - out->x) : v[2];
    out->h = (v[3] > 1.0 - out->y) ? (1.0 - out->y) : v[3];
    return AICAM_OK;
}

aicam_status aicam_roi_rect(const aicam_roi *r, int img_w, int img_h,
                            int *x0, int *y0, int *x1, int *y1)
{
    int ax0;
    int ay0;
    int ax1;
    int ay1;

    if (r == NULL || x0 == NULL || y0 == NULL || x1 == NULL || y1 == NULL || img_w <= 0
        || img_h <= 0) {
        return AICAM_ERR_ARG;
    }
    /* llround：四舍五入，与语言环境无关（不受 locale 的银行家舍入影响） */
    ax0 = (int)llround(r->x * (double)img_w);
    ay0 = (int)llround(r->y * (double)img_h);
    ax1 = (int)llround((r->x + r->w) * (double)img_w);
    ay1 = (int)llround((r->y + r->h) * (double)img_h);
    if (ax0 < 0) {
        ax0 = 0;
    }
    if (ay0 < 0) {
        ay0 = 0;
    }
    if (ax1 > img_w) {
        ax1 = img_w;
    }
    if (ay1 > img_h) {
        ay1 = img_h;
    }
    if (ax1 <= ax0 || ay1 <= ay0) {
        /* ROI 小于半个像素：裁出来是空图。这种情况拒绝，而不是悄悄扩到 1 像素——
         * 悄悄扩边等于改了客户标准划定的区域。 */
        return AICAM_ERR_ARG;
    }
    *x0 = ax0;
    *y0 = ay0;
    *x1 = ax1;
    *y1 = ay1;
    return AICAM_OK;
}

int aicam_roi_is_full(const aicam_roi *r)
{
    if (r == NULL) {
        return 1;
    }
    return (r->x <= AICAM_ROI_EPS && r->y <= AICAM_ROI_EPS && r->w >= 1.0 - AICAM_ROI_EPS
            && r->h >= 1.0 - AICAM_ROI_EPS) ? 1 : 0;
}

aicam_status aicam_roi_format(const aicam_roi *r, char *buf, size_t cap)
{
    int n;

    if (r == NULL || buf == NULL || cap == 0u) {
        return AICAM_ERR_ARG;
    }
    n = snprintf(buf, cap, "%.9g,%.9g,%.9g,%.9g", r->x, r->y, r->w, r->h);
    if (n <= 0 || (size_t)n >= cap) {
        return AICAM_ERR_NOMEM;
    }
    return AICAM_OK;
}
