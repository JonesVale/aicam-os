/* evidence/replay.h —— B-10 复现器：把证据包里记的结论重算一遍
 *
 * 复现器的价值不在"再算一次"，而在"逐项说出哪一项对不上"。所以它比的是：
 * 帧摘要、特征向量、距离、结论、模板摘要、逐层摘要链——六项各自给结论，
 * 最后报告第一处不一致。任何一项对不上都算复现失败，不合并成"大致一致"。
 *
 * 这里只做"解析记录 + 逐项比对"，不做 IO、不做解码：重放的通路必须是
 * pipeline/frame.c 那一条，和出结论时走的完全同一条。
 */
#ifndef AICAM_EVIDENCE_REPLAY_H
#define AICAM_EVIDENCE_REPLAY_H

#include "common/base.h"
#include "common/err.h"
#include "judge/verdict.h"

/* 证据包里那条 JSON 记录的可比对字段（不解析 frame_id：它可能带引号转义，
 * 而它对复现没有作用，取它只会引入一个转义 bug 面）。 */
typedef struct {
    char   verdict[8];
    double measured;
    double limit;
    char   clause[16];
    char   stage[24];
    char   frame_hash[24];
    char   tensor_chain[24];
    char   roi[64];      /* 可选：非全帧 ROI 才有；老包为空（A-06） */
} aicam_record;

/* 复现器逐项比对的上限。这个数字必须覆盖所有检查项：加一项检查而忘了调大，
 * 报告就会"少一行"——看起来复现通过，实际上那一项根本没比。目前是
 * pack.verify / frame_hash / features / measured / verdict / tensor_chain /
 * template.sha256 / weights.sha256 / decision.weight 共 9 项，留 3 个余量。 */
#define AICAM_REPLAY_MAX 12

typedef struct {
    char name[24];
    int  ok;
    char detail[48];
} aicam_replay_item;

typedef struct {
    aicam_replay_item items[AICAM_REPLAY_MAX];
    int               count;
    int               all_ok;
} aicam_replay_report;

/* 解析自己产出的那一行 JSON。缺键、数值非有限、长度超限一律 ERR_FORMAT。 */
aicam_status aicam_record_parse(const char *json, aicam_record *rec);

void aicam_replay_reset(aicam_replay_report *r);
aicam_status aicam_replay_note(aicam_replay_report *r, const char *name, int ok,
                               const char *detail);

/* 特征文本（每行一个数）与本次重算的特征逐位比较；max_diff 供报告展示。 */
aicam_status aicam_replay_features(const uint8_t *txt, size_t n, const float *cur, int d,
                                   double *max_diff, int *n_diff);

#endif /* AICAM_EVIDENCE_REPLAY_H */
