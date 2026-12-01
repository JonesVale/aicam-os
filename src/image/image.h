/* image/image.h —— 帧格式分派
 *
 * 判定链路只关心“一张 RGB888 位图”。取帧层把不同容器（JPEG / BMP）解成同一个
 * 形态，后面的 ROI、缩放、归一化、特征、摘要、证据包都不因格式分叉。
 *
 * 分派按文件头魔数，不看扩展名：扩展名会骗人，头不会。认不出的容器明确返回
 * AICAM_ERR_UNSUPPORTED（当前 PNG 也走这一档），让调用方把“格式没支持”与
 * “图坏了”分开报告——两者在现场是完全不同的处置。
 */
#ifndef AICAM_IMAGE_IMAGE_H
#define AICAM_IMAGE_IMAGE_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"

aicam_status aicam_image_decode_rgb(aicam_arena *a,
                                   const uint8_t *data, size_t len,
                                   uint8_t **rgb, int *width, int *height);

/* 给诊断输出用：按魔数报容器名，认不出返回 "unknown" */
const char *aicam_image_magic_name(const uint8_t *data, size_t len);

#endif /* AICAM_IMAGE_IMAGE_H */
