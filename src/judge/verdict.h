/* judge/verdict.h —— 判定与结构化输出（A-10 / B-05）
 *
 * 一条判定记录只回答四个问题：按哪一条标准、量到了什么、跟阈值比是过还是不过、
 * 证据是哪一个。裁决权在客户，所以这里只出"结论 + 依据 + 指纹"，不出建议。
 *
 * 字段刻意保持窄：标准条款号、阶段名、核名都由程序填且限定字符集，
 * 这样 JSON 输出不需要转义逻辑，也就不会因为转义 bug 产出半截文本。
 */
#ifndef AICAM_JUDGE_VERDICT_H
#define AICAM_JUDGE_VERDICT_H

#include "common/base.h"
#include "common/err.h"

typedef enum {
    AICAM_VERDICT_OK = 0,    /* 判合格 */
    AICAM_VERDICT_NG = 1,    /* 判不合格 */
    AICAM_VERDICT_HOLD = 2   /* 依据不足，挂起：不猜 */
} aicam_verdict;

typedef enum {
    AICAM_CMP_GE = 0,   /* measured >= limit 判 NG */
    AICAM_CMP_LE = 1,   /* measured <= limit 判 NG */
    AICAM_CMP_ABS_GE = 2 /* |measured| >= limit 判 NG */
} aicam_cmp;

typedef struct {
    aicam_verdict verdict;
    aicam_cmp     cmp;
    double        measured;
    double        limit;
    char          rule_id[24];   /* 内部规则编号，如 R-4.2-char */
    char          clause[16];    /* 标准条款号，如 "4.2" */
} aicam_rule_result;

/* 按比较符给出结论；|measured| 出现 NaN 时一律 HOLD（不把异常当成合格） */
aicam_status aicam_rule_apply(aicam_rule_result *r);

/* 一条完整的判定记录：规则结果 + 证据指纹 */
typedef struct {
    char        frame_id[64];     /* 帧标识（文件名或流水号），字符集受限 */
    aicam_rule_result rule;
    uint64_t    frame_hash;       /* 帧像素摘要 */
    uint64_t    tensor_chain;     /* B-04 的逐层摘要链 */
    char        stage[24];        /* 分歧落在哪一阶段，如 char_segment */
    char        kernel[24];       /* 实际使用的核，如 gemm.avx2 */
    char        roi[64];          /* ROI 归一化坐标 "x,y,w,h"；全帧时为空（A-06） */
    /* B-05：这条结论用的是哪一份权重（权重文件全部字节的 SHA-256，64 hex）。
     * 空串表示"本次调用没有权重"（例如只用模板做单元测试），此时不输出该字段——
     * 记录里宁可少一个字段，也不写一个假指纹。 */
    char        weight_sha256[68];
} aicam_decision;

const char *aicam_verdict_str(aicam_verdict v);

#endif /* AICAM_JUDGE_VERDICT_H */
