/* host/batch.h —— 批次清单与耗时统计（A-12 的宿主侧）
 *
 * 复核 1000 张图这件事，有两个数必须是实测的、不能是估的：一次运行里每帧多久、
 * 结论分布如何。这两件事都只属于宿主层——判定记录里不放时间戳（时间戳由客户的
 * 采集系统打），否则同一帧两次复核会得到两份不同的记录。
 *
 * 清单是纯文本，一行一个帧路径，`#` 注释；相对路径按清单所在目录解析
 * （和规则集同一个口径：清单连同帧目录一起搬走不会断）。
 */
#ifndef AICAM_HOST_BATCH_H
#define AICAM_HOST_BATCH_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"
#include "image/roi.h"

#define AICAM_BATCH_MAX       4096
#define AICAM_BATCH_PATH_CAP  192
#define AICAM_BATCH_ID_CAP    40

/* 浸泡门禁的内存容差（KB）。不是"允许涨 4MB"，而是"第一轮之后峰值涨过 4MB 就算漏"：
 * 第一轮已经付掉了映射、竞技场、模板这些一次性开销，之后的增长只会来自
 * 某条路径忘了复用静态区。4MB 给的是分配器抖动与页对齐的余量。 */
#define AICAM_SOAK_GROWTH_KB  4096

/* 清单一行 = 帧路径 + 可选的候选框后缀（A-07 前置的接入口）：
 *     frame.jpg
 *     frame.jpg roi=0.10,0.20,0.30,0.40
 *     frame.jpg roi=0.10,0.20,0.30,0.40 id=cand-07
 * roi 用归一化坐标，与规则集同一口径；给了 roi，就按这一块判，规则自带的 roi 被覆盖——
 * 候选框来自检测器，是"这一帧要看哪里"的最终决定，规则不该再改一次。
 * id 进 frame_id（写成 帧名#id），用于同一帧多个候选各自成一条记录。 */
typedef struct {
    char path[AICAM_BATCH_PATH_CAP];
    char label[AICAM_BATCH_ID_CAP];   /* 空串表示不是候选行 */
    int  has_roi;
    aicam_roi roi;
} aicam_batch_item;

typedef struct {
    aicam_batch_item *items;   /* 由调用方的竞技场提供，不动态分配 */
    int               count;
} aicam_batch;

/* 解析清单。空清单报 ERR_FORMAT（"零帧"不是一个可交付的复核结果）；
 * 路径超长、行超长、条目超上限一律整份拒绝，不静默截断——静默丢帧会让覆盖率算错。 */
aicam_status aicam_batch_load(aicam_arena *a, aicam_batch *b, const char *manifest);

/* 最近秩百分位：P95 不是插值出来的中间值，而是"第 95% 个真实样本"。
 * samples 会被就地排序。n<=0 时输出 0。 */
void aicam_batch_percentiles(double *samples, int n, double *p50, double *p95);

#endif /* AICAM_HOST_BATCH_H */
