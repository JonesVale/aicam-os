/* kernel/weights.h —— 权重容器（A-08）
 *
 * 不用 safetensors / gguf：格式一多，"到底加载了哪一份权重"就说不清了。
 * 这里只定义一种容器，随证据一起冻结：
 *
 *   header   : magic(u32) | version(u32) | count(u32) | reserved(u32)
 *   entry[i] : name[32] | dtype(u32) | ndim(u32) | dim[4](i32) | offset(u64) | bytes(u64)
 *   payload  : 从 64 字节对齐处开始，offset 相对 payload 起点，行优先存放
 *
 * 加载只做校验与索引，不解释结构：名字里是什么、有几层，由调用方按模型规范绑定。
 * 校验项写死：魔数、版本、count 上界、每个 entry 的形状与字节数自洽、offset 不越界。
 */
#ifndef AICAM_KERNEL_WEIGHTS_H
#define AICAM_KERNEL_WEIGHTS_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"
#include "kernel/tensor.h"

#define AICAM_W_MAGIC   0x57434941u   /* 'AICW' */
#define AICAM_W_VERSION 1u
#define AICAM_W_NAME    32
#define AICAM_W_MAX     4096

typedef struct {
    char        name[AICAM_W_NAME];
    aicam_dtype dt;
    int         ndim;
    int         dim[4];
    size_t      offset;
    size_t      bytes;
} aicam_w_entry;

typedef struct {
    const uint8_t      *payload;
    size_t              payload_bytes;
    int                 count;
    const aicam_w_entry *entries;   /* 竞技场切出，按文件顺序 */
} aicam_weights;

aicam_status aicam_weights_load(aicam_arena *a, const uint8_t *buf, size_t len, aicam_weights *w);

/* 按名字取张量视图。形状或类型与声明不符即报错——不做隐式 reshape。 */
aicam_status aicam_weights_bind(const aicam_weights *w, const char *name,
                                aicam_dtype dt, int ndim, const int *dim,
                                aicam_tensor *out);

int aicam_weights_count(const aicam_weights *w);
const char *aicam_weights_name(const aicam_weights *w, int i);

#endif /* AICAM_KERNEL_WEIGHTS_H */
