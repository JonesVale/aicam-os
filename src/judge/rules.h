/* judge/rules.h —— 提示词与条款绑定（A-11）
 *
 * A-10 之前，模板和条款是一条命令行的两个参数：谁在跑、跑的是哪一条规矩，
 * 只存在于那次调用的 shell 历史里。这对外部审计是不可接受的——客户拿到一份
 * 结论，必须能回答"这条结论是按哪一版标准、哪一条款、哪个模板、多少阈值判的"。
 *
 * 所以把绑定关系写成文件，而不是写在命令里。规则集是一个纯文本文件：
 *
 *   # 注释行；空行忽略
 *   standard GB/T 12345-2020 字符核对
 *   R-4.2-char  cosine 0.999900  tmpl/char.aicw  4.2.1
 *   R-4.2-region cosine 0.995000 tmpl/char.aicw  4.2.3  roi=0.1,0.1,0.8,0.8
 *
 * 每行五个必填字段：规则编号、度量（l2 / cosine）、阈值、模板容器、条款号；
 * 第六个字段可选，写法只有一种：roi=x,y,w,h（相对整帧的归一化坐标，A-06）。
 * 标准里有条款只看局部区域时，ROI 必须跟着条款走而不是跟着命令行走——
 * 否则"按哪块区域判"又回到了那次调用的 shell 历史里。
 * 模板路径若为相对路径，按**规则文件所在目录**解析——规则集连同模板一起搬走，
 * 绑定关系不会因为换了工作目录而断掉（这是运维最常踩的一个坑）。
 *
 * 字段宽度刻意很窄（条款号 15 字符、编号 23 字符），因为它最终要进
 * aicam_decision 的定长字段。标准名整份只在文件头绑定一次，条款号只写编号，
 * 两者不重复存放。
 */
#ifndef AICAM_JUDGE_RULES_H
#define AICAM_JUDGE_RULES_H

#include "common/base.h"
#include "common/err.h"
#include "image/roi.h"
#include "judge/template.h"

#define AICAM_RULES_MAX        16
#define AICAM_RULE_ID_CAP      24
#define AICAM_RULE_CLAUSE_CAP  16
#define AICAM_RULE_PATH_CAP    256
#define AICAM_RULE_STD_CAP     48

typedef struct {
    char          id[AICAM_RULE_ID_CAP];
    char          clause[AICAM_RULE_CLAUSE_CAP];
    char          tmpl_path[AICAM_RULE_PATH_CAP];
    aicam_metric  metric;
    double        threshold;
    int           has_roi;   /* 0 = 整帧；1 = 该条款只看 roi 划定的区域（A-06） */
    aicam_roi     roi;
} aicam_rule;

typedef struct {
    char       standard[AICAM_RULE_STD_CAP];   /* 标准名，空串表示未声明 */
    int        count;
    aicam_rule rules[AICAM_RULES_MAX];
} aicam_rules;

/* 解析规则集。任何一处不合法都整份拒绝（ERR_FORMAT），不做"跳过这行继续跑"——
 * 少一条规则意味着少一条标准，静默丢掉会让复核结论失去依据。
 * 编号重复报 ERR_STATE；文件不存在报 ERR_IO；零条规则报 ERR_FORMAT。 */
aicam_status aicam_rules_load(aicam_rules *rs, const char *path);

#endif /* AICAM_JUDGE_RULES_H */
