/* emit/push.h —— 判定记录的推送出口（D-01）
 *
 * 复核引擎在客户现场的第一职责是"结论要能进到客户系统里"，而不是停在 `out.jsonl`。
 * 这一层只做一件事：把**一行判定记录**（已序列化好的 JSON）投递出去。
 *
 * 为什么不做消息队列、不做 MQTT：客户现场最普遍的接口是内网 HTTP POST（网关、MES、
 * 自建服务都在这一档）；协议一旦引入 SDK 就得管依赖与版本，与"单二进制、无外网"的
 * 交付纪律冲突。需要 MQTT 时在外面加一个转发器，不把协议栈塞进判定链路。
 *
 * 两个硬约束：
 *   1. **判定路径不因为投递失败而失败**：投递失败时记录落到本地 spool，本地记录与证据包
 *      仍然完整（现场断网是常态，而不是异常）；
 *   2. **不静默丢记录**：成功与缓存各自计数并在 stderr 报出来；缓存文件按行追加，
 *      `--spool-flush` 可按原顺序补投。
 */
#ifndef AICAM_EMIT_PUSH_H
#define AICAM_EMIT_PUSH_H

#include "common/base.h"
#include "common/err.h"

#define AICAM_PUSH_HOST_CAP 128
#define AICAM_PUSH_PATH_CAP 256
#define AICAM_PUSH_DEFAULT_PORT 80

typedef struct {
    char host[AICAM_PUSH_HOST_CAP];
    int  port;
    char path[AICAM_PUSH_PATH_CAP];
} aicam_push_target;

/* 解析 http://host[:port][/path]；https 明确拒绝（不假装支持 TLS）。 */
aicam_status aicam_push_parse(const char *url, aicam_push_target *t);

/* 一次 POST；要求 2xx，否则返回 ERR_IO。body 是一行 JSON（不含结尾换行）。 */
aicam_status aicam_push_post(const aicam_push_target *t, const char *body, size_t len,
                             int timeout_ms);

/* 追加到 <dir>/push-spool.jsonl（目录不存在则创建一级）。 */
aicam_status aicam_push_spool(const char *dir, const char *body, size_t len);

#endif /* AICAM_EMIT_PUSH_H */
