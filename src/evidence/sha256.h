/* evidence/sha256.h —— SHA-256（FIPS 180-4）
 *
 * 为什么自己写：证据的完整性不能靠 64 位 FNV——它能防"手滑"，防不了"改一个字节
 * 而保持校验和"（碰撞成本太低）。这里按标准实现 SHA-256，流式接口，
 * 输出 32 字节；已知向量在单测里逐条核对，不靠"看起来对"。
 */
#ifndef AICAM_EVIDENCE_SHA256_H
#define AICAM_EVIDENCE_SHA256_H

#include "common/base.h"

typedef struct {
    uint32_t h[8];
    uint64_t total;      /* 已处理字节数 */
    uint8_t  buf[64];
    size_t   used;
} aicam_sha256_ctx;

void aicam_sha256_init(aicam_sha256_ctx *c);
void aicam_sha256_update(aicam_sha256_ctx *c, const void *data, size_t len);
void aicam_sha256_final(aicam_sha256_ctx *c, uint8_t out[32]);

/* 一次性算完，等价于 init+update+final */
void aicam_sha256(const void *data, size_t len, uint8_t out[32]);

#endif /* AICAM_EVIDENCE_SHA256_H */
