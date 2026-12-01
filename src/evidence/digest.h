/* evidence/digest.h —— 逐层张量摘要链（B-04）
 *
 * 要解决的问题：判定出了分歧时，必须能一句话说清"分在哪一层"。
 * 做法是给每一层算一个张量校验和，再按层序把它们串成一条链：
 *
 *   chain_0 = FNV 初始值
 *   chain_i = H(chain_{i-1}, 层名, 形状, 层张量校验和)
 *
 * 链的意义：任一层偏了，链断在那一层，后面全变——所以定位只需比对到第一个
 * 不同的记录，而不是把整份中间结果都存下来（存也存不起，0.6B 主干一层就几十 MB）。
 *
 * 口径固定：字节序按小端显式写入，不依赖机器；层名参与哈希，改名即视为不同。
 */
#ifndef AICAM_EVIDENCE_DIGEST_H
#define AICAM_EVIDENCE_DIGEST_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"
#include "kernel/tensor.h"

#define AICAM_DIGEST_NAME 48

typedef struct {
    char        name[AICAM_DIGEST_NAME];
    int         ndim;
    int         dim[4];
    uint64_t    tensor_hash;
    uint64_t    chain;
} aicam_digest_rec;

typedef struct {
    int               count;
    int               cap;
    uint64_t          chain;
    aicam_digest_rec *recs;
} aicam_digest;

/* cap 是层数上限：超了直接报错，不覆盖旧记录——摘要链不能"悄悄丢层" */
aicam_status aicam_digest_init(aicam_arena *a, int cap, aicam_digest *d);

aicam_status aicam_digest_add(aicam_digest *d, const char *name, const aicam_tensor *t);

uint64_t aicam_digest_chain(const aicam_digest *d);

/* 字节流摘要（FNV-1a 64，与小端口径无关）：用于"这一帧的像素"这种非 f32 数据。
 * 与张量校验和是同族但不同域——不要拿两者互相比较。 */
uint64_t aicam_digest_bytes(const void *p, size_t n);

const aicam_digest_rec *aicam_digest_at(const aicam_digest *d, int i);

/* 找第一个不同的位置：返回索引；完全相同返回 -1；长度不同返回较短的那一侧长度。
 * 名字写进 out（调用方缓冲），便于报告里直接引用。 */
int aicam_digest_first_diff(const aicam_digest *x, const aicam_digest *y,
                            char *out_name, size_t out_cap);

#endif /* AICAM_EVIDENCE_DIGEST_H */
