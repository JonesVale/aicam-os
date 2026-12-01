/* host/clock.h —— 单调时钟
 * 判定路径禁止读系统时间（wall clock 会进入证据，导致同一帧每次记录不同）。
 * 这里只提供单调纳秒，专用于耗时测量与阶段记录。
 */
#ifndef AICAM_HOST_CLOCK_H
#define AICAM_HOST_CLOCK_H

#include "common/base.h"

typedef int64_t aicam_ns;

aicam_ns aicam_now_ns(void);

/* 毫秒表示，仅用于日志与报告，不参与判定 */
AICAM_INLINE double aicam_ns_to_ms(aicam_ns ns) { return (double)ns / 1000000.0; }

#endif /* AICAM_HOST_CLOCK_H */
