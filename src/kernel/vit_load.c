/* kernel/vit_load.c —— 从权重容器装配整塔（A-08 续） */
#include "kernel/vit_load.h"

#include <stdio.h>
#include <string.h>

/* 取某个名字的 f32 视图。容器里是 f16 时展开到竞技场（64 字节对齐）。 */
static aicam_status get_f32(aicam_arena *a, const aicam_weights *w, const char *name, int ndim,
                            const int *dim, const float **out, const char **err_name)
{
    aicam_tensor t;
    aicam_status st;
    size_t       i;

    *err_name = name;   /* 失败时用它点名，成功时由调用方清空 */
    st = aicam_weights_bind(w, name, AICAM_DT_F32, ndim, dim, &t);
    if (st == AICAM_OK) {
        *out = (const float *)t.data;
        *err_name = NULL;
        return AICAM_OK;
    }
    if (st != AICAM_ERR_FORMAT) {
        return (st == AICAM_ERR_STATE) ? AICAM_ERR_STATE : st;   /* 名字不在容器里 */
    }

    /* 形状对但类型不是 f32：按 f16 再试一次，成功则展开 */
    {
        aicam_tensor t16;
        float       *dst;
        size_t       n;

        st = aicam_weights_bind(w, name, AICAM_DT_F16, ndim, dim, &t16);
        if (st != AICAM_OK) {
            return st;   /* 形状确实不对 */
        }
        n = t16.count;
        dst = (float *)aicam_arena_alloc(a, n * sizeof(float), 64u);
        if (dst == NULL) {
            return AICAM_ERR_NOMEM;
        }
        for (i = 0; i < n; i++) {
            dst[i] = aicam_tensor_get_f32(&t16, i);
        }
        *out = dst;
        *err_name = NULL;
        return AICAM_OK;
    }
}

aicam_status aicam_vit_load(aicam_arena *a, const aicam_weights *w, const aicam_vit_cfg *cfg,
                            aicam_vit *v)
{
    return aicam_vit_load_named(a, w, cfg, v, NULL);
}

aicam_status aicam_vit_load_auto(aicam_arena *a, const aicam_weights *w, aicam_vit *v,
                                 const char **err_name)
{
    aicam_vit_cfg cfg;
    aicam_tensor  t;
    int           dims[1];
    float         eps;
    int           i;
    aicam_status  st;

    if (a == NULL || w == NULL || v == NULL) {
        return AICAM_ERR_ARG;
    }
    dims[0] = 8;
    st = aicam_weights_bind(w, "config", AICAM_DT_F32, 1, dims, &t);
    if (st != AICAM_OK) {
        if (err_name != NULL) {
            *err_name = "config";
        }
        return (st == AICAM_ERR_STATE) ? AICAM_ERR_STATE : AICAM_ERR_FORMAT;
    }
    cfg.patch = (int)aicam_tensor_get_f32(&t, 0u);
    cfg.d_model = (int)aicam_tensor_get_f32(&t, 1u);
    cfg.n_heads = (int)aicam_tensor_get_f32(&t, 2u);
    cfg.mlp_dim = (int)aicam_tensor_get_f32(&t, 3u);
    cfg.n_layers = (int)aicam_tensor_get_f32(&t, 4u);
    cfg.image_h = (int)aicam_tensor_get_f32(&t, 5u);
    cfg.image_w = (int)aicam_tensor_get_f32(&t, 6u);
    eps = aicam_tensor_get_f32(&t, 7u);
    cfg.eps = (eps > 0.0f && eps < 1.0f) ? eps : 1e-5f;

    /* 配置值必须是整数语义，小数说明容器写错了 */
    for (i = 0; i < 7; i++) {
        float val = aicam_tensor_get_f32(&t, (size_t)i);
        if (!(val > 0.0f) || val != (float)(int)val || val > 4096.0f) {
            return AICAM_ERR_FORMAT;
        }
    }
    return aicam_vit_load_named(a, w, &cfg, v, err_name);
}

aicam_status aicam_vit_load_named(aicam_arena *a, const aicam_weights *w,
                                  const aicam_vit_cfg *cfg, aicam_vit *v,
                                  const char **err_name)
{
    const char   *err = NULL;
    aicam_vit_block *blocks;
    const float  *pp;
    int           dims[4];
    int           seq;
    int           i;
    int           d;
    char          name[64];
    aicam_status  st;
    const char   **slot = (err_name != NULL) ? err_name : &err;

    if (err_name != NULL) {
        *err_name = NULL;
    }
    if (a == NULL || w == NULL || cfg == NULL || v == NULL) {
        return AICAM_ERR_ARG;
    }
    if (cfg->image_h <= 0 || cfg->image_w <= 0 || cfg->patch <= 0 || cfg->d_model <= 0
        || cfg->n_heads <= 0 || cfg->mlp_dim <= 0 || cfg->n_layers <= 0) {
        return AICAM_ERR_ARG;
    }
    if (cfg->image_h % cfg->patch != 0 || cfg->image_w % cfg->patch != 0) {
        return AICAM_ERR_ARG;
    }
    if (cfg->d_model % cfg->n_heads != 0) {
        return AICAM_ERR_ARG;
    }

    d = cfg->d_model;
    seq = 1 + (cfg->image_h / cfg->patch) * (cfg->image_w / cfg->patch);

    blocks = (aicam_vit_block *)aicam_arena_alloc(a,
                                                 (size_t)cfg->n_layers * sizeof(aicam_vit_block),
                                                 64u);
    if (blocks == NULL) {
        return AICAM_ERR_NOMEM;
    }

    /* patch 权重：get_f32 已保证拿到 f32 缓冲（f16 会在这一步展开），
     * 组一个 2 维 f32 张量视图交给 patch embed。 */
    dims[0] = d;
    dims[1] = 3 * cfg->patch * cfg->patch;
    {
        aicam_tensor *pt;
        const float  *wp;

        st = get_f32(a, w, "patch.weight", 2, dims, &wp, slot);
        if (st != AICAM_OK) {
            return st;
        }
        pt = (aicam_tensor *)aicam_arena_alloc(a, sizeof(aicam_tensor), 64u);
        if (pt == NULL) {
            return AICAM_ERR_NOMEM;
        }
        pt->dt = AICAM_DT_F32;
        pt->ndim = 2;
        pt->dim[0] = dims[0];
        pt->dim[1] = dims[1];
        pt->dim[2] = 0;
        pt->dim[3] = 0;
        pt->count = (size_t)dims[0] * (size_t)dims[1];
        pt->data = (void *)wp;
        v->patch_w = pt;
    }
    dims[0] = d;
    st = get_f32(a, w, "patch.bias", 1, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->patch_b = pp;

    /* cls / pos */
    dims[0] = d;
    st = get_f32(a, w, "cls", 1, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->cls_emb = pp;

    dims[0] = seq;
    dims[1] = d;
    st = get_f32(a, w, "pos", 2, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->pos_emb = pp;

    /* pre/post LN */
    dims[0] = d;
    st = get_f32(a, w, "ln_pre.weight", 1, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->ln_pre_w = pp;
    st = get_f32(a, w, "ln_pre.bias", 1, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->ln_pre_b = pp;
    st = get_f32(a, w, "ln_post.weight", 1, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->ln_post_w = pp;
    st = get_f32(a, w, "ln_post.bias", 1, dims, &pp, slot);
    if (st != AICAM_OK) {
        return st;
    }
    v->ln_post_b = pp;

    /* blocks */
    for (i = 0; i < cfg->n_layers; i++) {
        aicam_vit_block *b = &blocks[i];
        const float     *fp;
        aicam_status     s;

        b->seq_len = seq;
        b->d_model = d;
        b->n_heads = cfg->n_heads;
        b->mlp_dim = cfg->mlp_dim;
        b->eps = cfg->eps;

        dims[0] = d;
#define LOAD1(field, leaf)                                                        \
        do {                                                                      \
            (void)snprintf(name, sizeof name, "blocks.%d." leaf, i);              \
            s = get_f32(a, w, name, 1, dims, &fp, slot);                          \
            if (s != AICAM_OK) {                                                  \
                return s;                                                         \
            }                                                                     \
            b->field = fp;                                                        \
        } while (0)

        LOAD1(ln1_w, "ln1.weight");
        LOAD1(ln1_b, "ln1.bias");
        LOAD1(ln2_w, "ln2.weight");
        LOAD1(ln2_b, "ln2.bias");
        LOAD1(proj_b, "proj.bias");
        LOAD1(fc2_b, "fc2.bias");

        dims[0] = 3 * d;
        (void)snprintf(name, sizeof name, "blocks.%d.qkv.bias", i);
        s = get_f32(a, w, name, 1, dims, &fp, slot);
        if (s != AICAM_OK) {
            return s;
        }
        b->qkv_b = fp;

        dims[0] = 3 * d;
        dims[1] = d;
        (void)snprintf(name, sizeof name, "blocks.%d.qkv.weight", i);
        s = get_f32(a, w, name, 2, dims, &fp, slot);
        if (s != AICAM_OK) {
            return s;
        }
        b->qkv_w = fp;

        dims[0] = d;
        dims[1] = d;
        (void)snprintf(name, sizeof name, "blocks.%d.proj.weight", i);
        s = get_f32(a, w, name, 2, dims, &fp, slot);
        if (s != AICAM_OK) {
            return s;
        }
        b->proj_w = fp;

        dims[0] = cfg->mlp_dim;
        (void)snprintf(name, sizeof name, "blocks.%d.fc1.bias", i);
        s = get_f32(a, w, name, 1, dims, &fp, slot);
        if (s != AICAM_OK) {
            return s;
        }
        b->fc1_b = fp;

        dims[0] = cfg->mlp_dim;
        dims[1] = d;
        (void)snprintf(name, sizeof name, "blocks.%d.fc1.weight", i);
        s = get_f32(a, w, name, 2, dims, &fp, slot);
        if (s != AICAM_OK) {
            return s;
        }
        b->fc1_w = fp;

        dims[0] = d;
        dims[1] = cfg->mlp_dim;
        (void)snprintf(name, sizeof name, "blocks.%d.fc2.weight", i);
        s = get_f32(a, w, name, 2, dims, &fp, slot);
        if (s != AICAM_OK) {
            return s;
        }
        b->fc2_w = fp;
#undef LOAD1
    }

    v->h = cfg->image_h;
    v->w = cfg->image_w;
    v->patch = cfg->patch;
    v->d_model = d;
    v->n_heads = cfg->n_heads;
    v->mlp_dim = cfg->mlp_dim;
    v->n_layers = cfg->n_layers;
    v->grid_h = cfg->image_h / cfg->patch;
    v->grid_w = cfg->image_w / cfg->patch;
    v->seq_len = seq;
    v->eps = cfg->eps;
    v->blocks = blocks;
    v->trace = NULL;        /* 轨迹默认不绑：装配不改判定结果，只提供一个可选出口 */
    v->trace_cap = 0;
    return AICAM_OK;
}
