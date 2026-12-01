/* host/arena.h —— 静态竞技场分配器
 *
 * 为什么不用 malloc：地址与对齐会随运行状态变化，进而改变 SIMD 分支走向，
 * 同一帧可能因此得到不同的末位结果。整个判定路径只允许一次分配发生在启动时。
 *
 * 规则：
 *   1. arena 只能由调用方提供的内存块初始化，自身从不申请内存；
 *   2. 分配只做指针推进，不复用、不合并、不释放（reset 仅供测试与进程重启使用）；
 *   3. 对齐必须是 2 的幂；零字节申请直接判错，避免同一地址被两次返回。
 */
#ifndef AICAM_HOST_ARENA_H
#define AICAM_HOST_ARENA_H

#include "common/base.h"
#include "common/err.h"

typedef struct {
    uint8_t *base;   /* 起点，已按 64 字节对齐 */
    size_t   size;   /* 可用总字节 */
    size_t   used;   /* 已推进字节 */
} aicam_arena;

/* 用一块外部内存初始化。mem 的地址不必对齐，内部会对齐到 64 字节并扣除损耗。 */
aicam_status aicam_arena_init(aicam_arena *a, void *mem, size_t bytes);

/* 从 parent 中切出一块连续区域，初始化为子竞技场。用于权重区、激活区、帧区、证据区互不越界。 */
aicam_status aicam_arena_sub(aicam_arena *parent, size_t bytes, aicam_arena *child);

/* 申请 bytes 字节，返回按 align 对齐的地址；预算不足返回 NULL，绝不回退到动态分配。 */
void *aicam_arena_alloc(aicam_arena *a, size_t bytes, size_t align);

/* 已用与剩余字节，进环境指纹与启动日志。 */
size_t aicam_arena_used(const aicam_arena *a);
size_t aicam_arena_left(const aicam_arena *a);

/* 只允许在测试与进程冷启动时调用，运行期调用即破坏确定性，代码评审须拒绝。 */
void aicam_arena_reset(aicam_arena *a);

/* 高水位：启动阶段一次性切完四区之后应恒等于 used，运行期不再增长。 */
size_t aicam_arena_high_water(const aicam_arena *a);

#endif /* AICAM_HOST_ARENA_H */
