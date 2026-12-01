/* image/resize.h —— 缩放（A-05）
 *
 * 为什么不用库：缩放的采样点选择与权重舍入会直接改变张量输入，进而改变判定。
 * 因此把规则写死在这里，并随证据一起冻结：半像素中心映射（align_corners=False）、
 * 双线性、14 位定点权重、固定累加次序。同一份输入在任何 x86-64 机器上同值，
 * 不依赖编译器是否把浮点收缩成 FMA。
 *
 * 不支持的内容明确不做：抗锯齿（area/box）缩放、双三次、任意色彩空间。
 * 需要这些的场景应当在取帧前解决（把图按目标尺寸抓），而不是在复核链路里插一手。
 */
#ifndef AICAM_IMAGE_RESIZE_H
#define AICAM_IMAGE_RESIZE_H

#include "common/base.h"
#include "common/err.h"

/* RGB888 双线性缩放。stride 以像素为单位。
 * 源与目标不得重叠；宽高必须为正。 */
aicam_status aicam_resize_bilinear(const uint8_t *src, int sw, int sh, int src_stride,
                                   uint8_t *dst, int dw, int dh, int dst_stride);

#endif /* AICAM_IMAGE_RESIZE_H */
