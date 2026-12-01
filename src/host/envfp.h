/* host/envfp.h —— B-06 环境指纹
 *
 * 判定结论只由"帧 + 权重 + 模板 + 条款"决定，环境不该进入结论——但**差异归因**需要它：
 * 两台机器跑同一帧出来不一样时，先要能回答"是不是 CPU 微码/编译器/内核不同"。
 * 所以环境指纹只进证据包，不进判定记录。
 *
 * 采什么、不采什么：
 *   · kernel release、arch、microcode、编译器标识、优化档、ISA 位、核数、竞技场字节数；
 *   · 不采主机名、不采用户、不采时间、不采 IP——证据包是要交给客户审计的，
 *     里面不该出现能识别"谁在哪台机器上跑的"东西。
 */
#ifndef AICAM_HOST_ENVFP_H
#define AICAM_HOST_ENVFP_H

#include "common/base.h"
#include "common/err.h"
#include "host/cpu.h"

#define AICAM_ENV_TEXT_CAP 640
#define AICAM_ENV_MICRO_CAP 24

typedef struct {
    char kernel[24];                    /* uname -r */
    char arch[24];                      /* uname -m */
    char microcode[AICAM_ENV_MICRO_CAP]; /* 如 "0x1a"；读不到写 "unknown" */
    char compiler[48];                  /* __VERSION__ 前 47 字符 */
    char build[24];                     /* 如 "O2 fp-contract=off" */
} aicam_env;

/* 从 /proc/cpuinfo 文本里抽第一个 "microcode : xxx" 的 xxx。
 * 文本里没有该字段返回 ERR_FORMAT（调用方决定是"写 unknown"还是"报错"）。 */
aicam_status aicam_env_microcode(const char *text, size_t len, char *out, size_t cap);

/* 采集当前环境。任何一项采不到都填 "unknown"，不因此失败——
 * 环境指纹的价值是"有记录"，因为采不到就拒绝出包反而让证据缺失。 */
void aicam_env_collect(aicam_env *e);

/* 拼成多行文本（每行 "key : value\n"）。cap 不足返回 ERR_NOMEM，不写半截。 */
aicam_status aicam_env_format(const aicam_env *e, const aicam_cpu_info *cpu, int cpus,
                              size_t arena_bytes, char *out, size_t cap);

#endif /* AICAM_HOST_ENVFP_H */
