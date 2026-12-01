/* evidence/pack.h —— 证据包（B-06）
 *
 * 一个证据包是一段自描述字节流，别人只拿这一个文件就能验：
 *
 *   0    magic "AICEVPK"   8 字节
 *   8    version           4 字节 = 1
 *   12   entry_count       4 字节
 *   16   manifest          32 字节（全部 payload 的 SHA-256）
 *   48   reserved          16 字节（写 0）
 *   64   entries...        每条：name[32] | len(u64) | sha256[32] | data
 *
 * 只有一层哈希：每条自身有摘要，manifest 再压一遍全体。这样"改一个字节"同时
 * 破坏条目摘要和 manifest，"删一条"改变 manifest，"换顺序"也改变 manifest。
 * 不写时间戳：判定路径不读系统时间，时间由人在报告层填。
 */
#ifndef AICAM_EVIDENCE_PACK_H
#define AICAM_EVIDENCE_PACK_H

#include "common/base.h"
#include "common/err.h"

#define AICAM_PACK_HDR   64
#define AICAM_PACK_NAME  32

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    int      count;
    int      finished;
} aicam_pack;

aicam_status aicam_pack_init(aicam_pack *p, uint8_t *buf, size_t cap);

/* 追加一条。名字超长、重名、容量不足都明确报错，不做截断或覆盖。 */
aicam_status aicam_pack_add(aicam_pack *p, const char *name, const uint8_t *data, size_t n);

/* 写头与 manifest。之后不允许再 added。 */
aicam_status aicam_pack_finish(aicam_pack *p, uint8_t manifest[32]);

const uint8_t *aicam_pack_data(const aicam_pack *p);
size_t aicam_pack_size(const aicam_pack *p);
int aicam_pack_count(const aicam_pack *p);

/* 离线校验：只吃字节，不信任任何字段。magic/版本/条数/每条摘要/manifest 全查，
 * 任何一处不符返回 ERR_FORMAT，并把第一个出问题的条目下标写进 bad_index
 * （-1 表示头部或 manifest 本身有问题）。 */
/* 按名取一条（只读视图）。名字不存在返回 ERR_STATE；长度字段越界返回 ERR_FORMAT。
 * 只做边界校验，不校验摘要——先跑 verify 再取，是有意为之的顺序。 */
aicam_status aicam_pack_get(const uint8_t *buf, size_t len, const char *name,
                            const uint8_t **data, size_t *n);

aicam_status aicam_pack_verify(const uint8_t *buf, size_t len, int *entry_count,
                               uint8_t manifest_out[32], int *bad_index);

#endif /* AICAM_EVIDENCE_PACK_H */
