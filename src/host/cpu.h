/* host/cpu.h —— 运行时指令集检查
 * 末位确定性要求我们只在一个确定的指令集窗口内运行。检查放在启动最前面：
 * 只要 AVX2/FMA/F16C 或 YMM 上下文缺失就直接拒绝启动，而不是等执行到 intrinsics 时收 SIGILL。
 * 这条检查同时是客户现场的“最低档”守门人。
 */
#ifndef AICAM_HOST_CPU_H
#define AICAM_HOST_CPU_H

#include "common/base.h"
#include "common/err.h"

typedef struct {
    int has_avx2;
    int has_fma;
    int has_f16c;
    int has_avx512f;
    int ymm_state_enabled;   /* XCR0 的 SSE 与 AVX 位，缺它就算有 AVX2 也不能用 YMM */
} aicam_cpu_info;

/* 采集一次，不随调用变化 */
void aicam_cpu_probe(aicam_cpu_info *out);

/* 满足最低要求返回 OK，否则返回 ERR_UNSUPPORTED */
aicam_status aicam_cpu_require(void);

#endif /* AICAM_HOST_CPU_H */
