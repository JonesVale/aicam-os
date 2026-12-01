/* kernel/vit_load.h —— 从权重容器装配整塔（A-08 续）
 *
 * 容器只认名字，不认模型。名字规范由这里定义（也是写容器时的规范）：
 *   patch.weight [d][3·P·P]   patch.bias [d]   cls [d]   pos [seq][d]
 *   ln_pre.weight/bias [d]    ln_post.weight/bias [d]
 *   blocks.{i}.ln1.weight/bias [d]   blocks.{i}.ln2.weight/bias [d]
 *   blocks.{i}.qkv.weight [3d][d]    blocks.{i}.qkv.bias [3d]
 *   blocks.{i}.proj.weight [d][d]    blocks.{i}.proj.bias [d]
 *   blocks.{i}.fc1.weight [mlp][d]   blocks.{i}.fc1.bias [mlp]
 *   blocks.{i}.fc2.weight [d][mlp]   blocks.{i}.fc2.bias [d]
 *
 * 缺一个名字、形状差一位，都直接报错并指出是哪一个——不做"缺就补零"，
 * 补零会让模型静默退化，而退化后的判定结果和真结果长得一样。
 *
 * f16 权重在这里展开成 f32 放进竞技场：展开发生在加载期，判定路径里不再有
 * 逐元素转换，时延可核算。f32 权重零拷贝，直接指向容器 payload。
 */
#ifndef AICAM_KERNEL_VIT_LOAD_H
#define AICAM_KERNEL_VIT_LOAD_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"
#include "kernel/vit.h"
#include "kernel/weights.h"

typedef struct {
    int   image_h;
    int   image_w;
    int   patch;
    int   d_model;
    int   n_heads;
    int   mlp_dim;
    int   n_layers;
    float eps;
} aicam_vit_cfg;

aicam_status aicam_vit_load(aicam_arena *a, const aicam_weights *w, const aicam_vit_cfg *cfg,
                            aicam_vit *v);

/* 缺哪个名字（失败时 err_name 指向容器里被查的那个名字，由调用方打印）。 */
aicam_status aicam_vit_load_named(aicam_arena *a, const aicam_weights *w,
                                  const aicam_vit_cfg *cfg, aicam_vit *v,
                                  const char **err_name);

/* 配置随权重一起冻结：容器里名为 "config" 的 1 维 8 元素张量
 * [patch, d_model, n_heads, mlp_dim, n_layers, image_h, image_w, eps]。
 * 这样"用哪个模型、什么分辨率"不会散落在两份文件里对不上。 */
aicam_status aicam_vit_load_auto(aicam_arena *a, const aicam_weights *w, aicam_vit *v,
                                 const char **err_name);

#endif /* AICAM_KERNEL_VIT_LOAD_H */
