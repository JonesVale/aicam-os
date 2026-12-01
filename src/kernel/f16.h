/* kernel/f16.h —— 半精度转换（A-08 前置）
 *
 * 不用 F16C：F16C 指令的舍入模式由 MXCSR 决定，而 MXCSR 是进程状态，谁改了它
 * 结果就变。复核链路要的是"同一输入在任何机器上同值"，所以这里用纯整数位运算
 * 自己实现，四舍五入到偶（round-to-nearest-even），不读也不改任何运行状态。
 */
#ifndef AICAM_KERNEL_F16_H
#define AICAM_KERNEL_F16_H

#include "common/base.h"

/* f32 → f16（IEEE 754 binary16），向量化友好，无分支错误码 */
uint16_t aicam_f32_to_f16(float v);

/* f16 → f32，无损展开 */
float aicam_f16_to_f32(uint16_t h);

#endif /* AICAM_KERNEL_F16_H */
