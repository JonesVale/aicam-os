/* pipeline/frame.h —— 一帧到特征（A-03…A-08 的公共通路）
 *
 * 为什么单独抽出来：可复现性的前提是"重放走的是同一条代码路径"。如果 --features、
 * --judge、--replay 各自写一遍 解码→缩放→归一化→前向，那么三者中任何一处改了参数、
 * 改了缩放顺序，都会让"同一帧重算"悄悄得出另一个结果，而且没人会发现。
 *
 * 所有中间结果都落在调用方给的竞技场里，本模块不分配内存、不读环境变量。
 * 唯一读的是单调时钟，且只为填 io 里的三段耗时（B-07）：这些数只进证据包的
 * timing.txt，不进判定记录——判定结论里出现时间，同一帧两次复核就不再相等。
 * 帧数据（解码后的 RGB 与归一化后的 CHW）放 frames 区，激活与输出放 acts 区，
 * 这样"吃内存的是张量"和"吃内存的是激活"两类预算不会被混在一起核算。
 */
#ifndef AICAM_PIPELINE_FRAME_H
#define AICAM_PIPELINE_FRAME_H

#include "common/base.h"
#include "common/err.h"
#include "image/roi.h"
#include "kernel/vit.h"
#include "host/arena.h"

typedef struct {
    int          img_w;      /* 原始帧宽 */
    int          img_h;      /* 原始帧高 */
    const uint8_t *rgb;      /* 解码后的 RGB888，3×img_h×img_w；帧摘要用这个口径 */
    size_t       rgb_count;
    const float *chw;        /* 3×h×w，可直接算摘要；不需要时传 NULL 给 out */
    size_t       chw_count;
    /* B-07 分段耗时（毫秒）。只用于证据与报告，不参与判定、不进 JSON 记录。
     * 调用方不传 io 时这三项不会被写。 */
    double       ms_decode;
    double       ms_prep;     /* 裁切 + 缩放 + 归一化 */
    double       ms_forward;  /* 视觉塔前向 */
} aicam_frame_io;

/* pooled 由调用方分配（v->d_model 个 float）。
 * jpeg 字节来自文件或证据包，本模块不关心来源。 */
aicam_status aicam_frame_features(aicam_arena *frames, aicam_arena *acts,
                                  const aicam_vit *v, const uint8_t *jpeg, size_t jlen,
                                  float *pooled, aicam_frame_io *io);

/* 带 ROI 的同一通路（A-06）：裁切发生在缩放之前——缩放归一化的是"标准划定的那块区域"，
 * 顺序反过来（先缩整帧再裁）就变成在缩放后的图上按比例找区域，边界会因为插值而漂移。
 * roi 传 NULL 或全帧时与 aicam_frame_features 完全等价（同一像素、同一指纹）。 */
aicam_status aicam_frame_features_roi(aicam_arena *frames, aicam_arena *acts,
                                       const aicam_vit *v, const uint8_t *jpeg, size_t jlen,
                                       const aicam_roi *roi, float *pooled,
                                       aicam_frame_io *io);

#endif /* AICAM_PIPELINE_FRAME_H */
