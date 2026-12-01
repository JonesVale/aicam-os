/* image/bmp.h —— 未压缩 BMP 解码（自有实现）
 *
 * 客户现场给的样品常是 BMP（屏幕截图/相机导出），不是 JPEG。判定链路只认
 * “一张 RGB 位图”，所以这里把 BMP 也接到同一条通路：解码后像素与 JPEG 通路
 * 完全一样（RGB888 行优先），ROI、缩放、归一化、摘要都不用改。
 *
 * 支持范围：BITMAPINFOHEADER 及更大的 DIB 头（V4/V5 同偏移）、BI_RGB 未压缩、
 * 8 位（调色板或灰度）、24 位、32 位（忽略 Alpha，取 BGR）、自下而上与自上而下。
 *
 * 不支持（明确返回 AICAM_ERR_UNSUPPORTED，不猜、不降级）：RLE4/RLE8、BITFIELDS
 * 掩码、1/4/16 位、OS/2 老式 12 字节头、内嵌 JPEG/PNG 的 BMP。
 * 不支持就是支持不了——硬把 16 位当 24 位读会得到一张“看起来正常”的错图。
 */
#ifndef AICAM_IMAGE_BMP_H
#define AICAM_IMAGE_BMP_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"

/* 解码为 RGB888；像素缓冲从竞技场切，运行期零动态分配。 */
aicam_status aicam_bmp_decode_rgb(aicam_arena *a,
                                 const uint8_t *data, size_t len,
                                 uint8_t **rgb, int *width, int *height);

#endif /* AICAM_IMAGE_BMP_H */
