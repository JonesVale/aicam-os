/* image/roi.h —— ROI 裁切（A-06）
 *
 * 为什么 ROI 要单独成一个模块、而不是在 main 里随手裁一下：ROI 是**标准的一部分**
 * （哪一块区域算数，是客户标准里写的），所以它必须可记录、可复算、可对拍。
 * 这里只做"归一化坐标 → 像素矩形"这一个换算，并且只允许一种换算方式。
 *
 * 坐标系取**相对完整帧的归一化坐标**（0..1，左上角为原点），不取像素坐标：
 * 同一份标准要能用在 1080p 和 4K 的来料上，写死像素就等于把标准绑死在分辨率上。
 * 等客户 P0-03 的坐标系定义到位，只需换这一层解释，上面所有调用点不用动。
 */
#ifndef AICAM_IMAGE_ROI_H
#define AICAM_IMAGE_ROI_H

#include "common/base.h"
#include "common/err.h"

typedef struct {
    double x;   /* 左边界，相对帧宽 */
    double y;   /* 上边界，相对帧高 */
    double w;   /* 宽，相对帧宽 */
    double h;   /* 高，相对帧高 */
} aicam_roi;

/* 解析 "x,y,w,h"（相对坐标）。越界、宽高非正、尾随多余字符一律 ERR_ARG——
 * 坐标含糊时宁可不判，也不要"大概裁一块"。
 * 允许误差 1e-9：标准里写 0.5+0.5 这种十进制小数，不该因为浮点表示被拒。 */
aicam_status aicam_roi_parse(const char *text, aicam_roi *out);

/* 归一化坐标 → 像素半开区间 [x0,x1)×[y0,y1)。取整用四舍五入（llround），
 * 保证"同一份标准 + 同一分辨率"必得同一矩形；裁完至少 1 像素，否则 ERR_ARG。 */
aicam_status aicam_roi_rect(const aicam_roi *r, int img_w, int img_h,
                            int *x0, int *y0, int *x1, int *y1);

/* 一帧上允许出现的不同 ROI 组数上限（A-06 第二步）：每条规则都看自己那块区域，
 * 每组都要在本帧临时区里另落一份 chw/pooled，组数越多内存按组累加。设上限是为了
 * 在规则写歪时当场报出来，而不是跑到第 N 组才 NOMEM、还只说一句"前向失败"。 */
#define AICAM_ROI_GROUPS_MAX 8

/* 是否覆盖整帧（全帧 ROI 等价于"没有 ROI"，记录里也就不写 roi 字段） */
int aicam_roi_is_full(const aicam_roi *r);

/* 规范写成 "x,y,w,h"（%.9g），用于判定记录与对拍；调用方给够 64 字节即可 */
aicam_status aicam_roi_format(const aicam_roi *r, char *buf, size_t cap);

#endif /* AICAM_IMAGE_ROI_H */
