/* host/pin.h —— 核绑定
 * 只做“把线程钉在一个物理核”，不做 isolcpus、不做 SCHED_FIFO：
 * 前者要改内核启动参数，后者要 root 且会把客户机上的别的进程饿死。
 */
#ifndef AICAM_HOST_PIN_H
#define AICAM_HOST_PIN_H

#include "common/base.h"
#include "common/err.h"

/* 把当前线程绑定到 cpu。成功返回 OK；平台不支持返回 ERR_UNSUPPORTED。 */
aicam_status aicam_pin_cpu(int cpu);

/* 当前线程实际所在核；不支持返回 -1。用于证据里的执行指纹。 */
int aicam_current_cpu(void);

/* 可用逻辑核数量。 */
int aicam_cpu_count(void);

#endif /* AICAM_HOST_PIN_H */
