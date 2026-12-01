/* host/rss.h —— 常驻内存读数（只为 A-12 的"连续运行内存不增长"这条门禁）
 *
 * 这条门禁最容易糊弄："看不出涨"不是证据。所以量法固定成：读 /proc/self/statm 的
 * 驻留页数 × 页大小，同一进程内逐轮采样，只和本轮的第一个采样点比。
 *
 * 放在 host 层而不是判定层：读进程状态属于宿主观测，一旦进了 judge/pipeline，
 * 判定结果就会随"跑在哪台机器、什么时刻"漂移，那正是三条硬纪律要封堵的东西。
 */
#ifndef AICAM_HOST_RSS_H
#define AICAM_HOST_RSS_H

#include "common/base.h"

/* 当前进程驻留集（KB）。读不到（非 Linux、statm 被裁剪）返回 -1，调用方必须区分
 * "读不到"和"没增长"——把 -1 当成 0 会让门禁永远通过。 */
long aicam_rss_kb(void);

#endif /* AICAM_HOST_RSS_H */
