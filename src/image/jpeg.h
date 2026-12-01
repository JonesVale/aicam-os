/* image/jpeg.h —— 基线 JPEG 解码（自有实现）
 *
 * 为什么不用 libjpeg：IDCT 的舍入方式与训练侧未必一致，逐像素差会超过 2，
 * 而“逐像素差 ≤2”是 A-04 的验收判据。自有实现能把舍入规则写死，并随证据一起冻结。
 *
 * 支持范围：基线顺序 DCT、8 位精度、单扫描、采样因子 1..4、含重启间隔。
 * 不支持（明确返回 ERR_FORMAT）：渐进式、算术编码、12 位精度、CMYK 四色。
 */
#ifndef AICAM_IMAGE_JPEG_H
#define AICAM_IMAGE_JPEG_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"

typedef struct {
    int width;
    int height;
    int components;
} aicam_jpeg_info;

aicam_status aicam_jpeg_info_parse(const uint8_t *data, size_t len, aicam_jpeg_info *info);

/* 解码为 RGB888。像素缓冲与中间平面全部从竞技场切，运行期零动态分配。 */
aicam_status aicam_jpeg_decode_rgb(aicam_arena *a,
                                   const uint8_t *data, size_t len,
                                   uint8_t **rgb, int *width, int *height);

#endif /* AICAM_IMAGE_JPEG_H */
