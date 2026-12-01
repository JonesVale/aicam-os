/* test/unit/test_roi.c —— A-06：归一化 ROI 的解析与像素换算
 *
 * 这里钉的是"含糊输入必须被拒"和"换算只有一种结果"：
 * ROI 属于客户标准，宽松一次，后面所有结论都带着一次没人知道的偏移。
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "image/roi.h"

int main(void)
{
    aicam_roi r;
    int       x0;
    int       y0;
    int       x1;
    int       y1;
    char      txt[64];

    /* 1) 正常解析 */
    CHECK_EQ_INT(aicam_roi_parse("0,0,1,1", &r), AICAM_OK);
    CHECK(r.x == 0.0 && r.y == 0.0 && r.w == 1.0 && r.h == 1.0);
    CHECK_EQ_INT(aicam_roi_is_full(&r), 1);

    CHECK_EQ_INT(aicam_roi_parse("0.25, 0.5 ,0.5,0.5", &r), AICAM_OK);
    CHECK(r.x == 0.25 && r.y == 0.5 && r.w == 0.5 && r.h == 0.5);
    CHECK_EQ_INT(aicam_roi_is_full(&r), 0);

    /* 2) 该拒的都要拒：少字段、多字段、越界、零宽、负坐标、非数字 */
    CHECK_EQ_INT(aicam_roi_parse("0,0,1", &r), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_parse("0,0,1,1,2", &r), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_parse("0,0,1,", &r), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_parse("0.5,0.5,0.6,0.4", &r), AICAM_ERR_ARG);   /* x+w>1 */
    CHECK_EQ_INT(aicam_roi_parse("0,0.5,1,0.6", &r), AICAM_ERR_ARG);       /* y+h>1 */
    CHECK_EQ_INT(aicam_roi_parse("0,0,0,1", &r), AICAM_ERR_ARG);           /* 零宽 */
    CHECK_EQ_INT(aicam_roi_parse("-0.1,0,1,1", &r), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_parse("a,b,c,d", &r), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_parse("", &r), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_parse(NULL, &r), AICAM_ERR_ARG);

    /* 3) 十进制小数不该被浮点表示误伤：0.1+0.2+0.7 的边界要放行 */
    CHECK_EQ_INT(aicam_roi_parse("0.1,0.2,0.9,0.8", &r), AICAM_OK);
    CHECK(r.x == 0.1 && fabs(r.y - 0.2) < 1e-12);

    /* 4) 像素换算：64x48 帧上的几种典型边界 */
    CHECK_EQ_INT(aicam_roi_parse("0,0,1,1", &r), AICAM_OK);
    CHECK_EQ_INT(aicam_roi_rect(&r, 64, 48, &x0, &y0, &x1, &y1), AICAM_OK);
    CHECK_EQ_INT(x0, 0);
    CHECK_EQ_INT(y0, 0);
    CHECK_EQ_INT(x1, 64);
    CHECK_EQ_INT(y1, 48);

    CHECK_EQ_INT(aicam_roi_parse("0.25,0.25,0.5,0.5", &r), AICAM_OK);
    CHECK_EQ_INT(aicam_roi_rect(&r, 64, 48, &x0, &y0, &x1, &y1), AICAM_OK);
    CHECK_EQ_INT(x0, 16);
    CHECK_EQ_INT(y0, 12);
    CHECK_EQ_INT(x1, 48);
    CHECK_EQ_INT(y1, 36);

    /* 0.5*63 = 31.5 → 四舍五入到 32（半进，不向偶数看齐） */
    CHECK_EQ_INT(aicam_roi_parse("0.5,0,0.5,1", &r), AICAM_OK);
    CHECK_EQ_INT(aicam_roi_rect(&r, 63, 48, &x0, &y0, &x1, &y1), AICAM_OK);
    CHECK_EQ_INT(x0, 32);
    CHECK_EQ_INT(x1, 63);

    /* 5) 亚像素宽度：拒绝，不悄悄扩成 1 像素 */
    CHECK_EQ_INT(aicam_roi_parse("0,0,0.0001,0.0001", &r), AICAM_OK);
    CHECK_EQ_INT(aicam_roi_rect(&r, 64, 48, &x0, &y0, &x1, &y1), AICAM_ERR_ARG);

    /* 6) 格式回写：能再读回同一个矩形（记录与对拍靠这一条） */
    CHECK_EQ_INT(aicam_roi_parse("0.25,0.25,0.5,0.5", &r), AICAM_OK);
    CHECK_EQ_INT(aicam_roi_format(&r, txt, sizeof txt), AICAM_OK);
    {
        aicam_roi back;
        int       bx0;
        int       by0;
        int       bx1;
        int       by1;
        CHECK_EQ_INT(aicam_roi_parse(txt, &back), AICAM_OK);
        CHECK_EQ_INT(aicam_roi_rect(&back, 64, 48, &bx0, &by0, &bx1, &by1), AICAM_OK);
        CHECK(bx0 == 16 && by0 == 12 && bx1 == 48 && by1 == 36);
    }
    CHECK_EQ_INT(aicam_roi_format(NULL, txt, sizeof txt), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_roi_format(&r, txt, 4u), AICAM_ERR_NOMEM);

    CHECK_SUMMARY("test_roi");
}
