/* evidence/diff.h —— 对拍引擎（B-11）：两个证据包差在哪一阶段
 *
 * 客户说"这一帧你们判 OK，我们复算出来 NG"，或者说"两台机器跑同一个模型，结果不一样"。
 * 这句话不能靠人翻日志，得由工具给出第一处差异，并且**落到阶段**上：
 *
 *   采集/裁切 → 解码/缩放 → 前向（权重/塔/预处理） → 模板 → 度量 → 规则（阈值/条款）
 *
 * 判定的不是"谁对"，是"差在哪一步"。所以本模块只吃两个包里的记录，不重算、不加载权重——
 * 这意味着它能在客户的审计机上跑，甚至在没有模型文件的机器上跑。
 *
 * 归因顺序是有讲究的：先看输入帧字节，再看 RGB 哈希，再看逐层指纹，再看特征，再看模板，
 * 再看距离，最后看阈值/条款。取最先出现差异的那一层，因为后面的差异都是它的后果。
 *
 * trace.txt（可选条目）是塔内每一层的输出指纹。特征不同只能说明"前向不一样"，而指纹能
 * 说出"从第几层开始不一样"——权重装载错位、patch embed 通道顺序错、某层精度档位不同，
 * 三类问题落在不同的层号上。老包没有这条，缺了就跳过，不影响其余比对。
 */
#ifndef AICAM_EVIDENCE_DIFF_H
#define AICAM_EVIDENCE_DIFF_H

#include "common/base.h"
#include "common/err.h"

#define AICAM_DIFF_MAX 9
#define AICAM_DIFF_NAME 24
#define AICAM_DIFF_DETAIL 160

typedef enum {
    AICAM_DIFF_SAME = 0,
    AICAM_DIFF_INPUT,     /* frame.jpg 不同：输入帧本身不同，两份结论不可比 */
    AICAM_DIFF_DECODE,    /* 帧字节相同但 RGB 哈希不同：解码/缩放实现不同 */
    AICAM_DIFF_FORWARD,   /* RGB 相同但特征不同：权重、预处理或塔实现不同 */
    AICAM_DIFF_TEMPLATE,  /* 特征相同但模板版本不同 */
    AICAM_DIFF_METRIC,    /* 模板与特征相同但距离不同：度量实现不同 */
    AICAM_DIFF_RULE       /* 距离相同但阈值/条款/比较符不同：规则口径不同 */
} aicam_diff_stage;

typedef struct {
    char name[AICAM_DIFF_NAME];
    int  ok;
    char detail[AICAM_DIFF_DETAIL];
} aicam_diff_item;

typedef struct {
    aicam_diff_item items[AICAM_DIFF_MAX];
    int             count;
    aicam_diff_stage stage;
    int             all_same;
} aicam_diff_report;

const char *aicam_diff_stage_str(aicam_diff_stage s);

/* 两个包都必须先通过 aicam_pack_verify（坏包直接 ERR_FORMAT，不比对"半个包"）。 */
aicam_status aicam_diff_packs(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen,
                              aicam_diff_report *r);

#endif /* AICAM_EVIDENCE_DIFF_H */
