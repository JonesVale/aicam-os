/* src/main.c —— 进程入口
 * 子命令即能力边界：环境指纹、单帧解码、通路一致、证据包、复现、对拍、规则判定、
 * 批次/浸泡、权重转换、包维护。所有子命令共用一条 pipeline，不各自实现一份。
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"
#include "host/batch.h"
#include "host/clock.h"
#include "host/cpu.h"
#include "host/envfp.h"
#include "host/filemap.h"
#include "host/packs.h"
#include "host/pin.h"
#include "host/rss.h"
#include "evidence/diff.h"
#include "evidence/digest.h"
#include "evidence/fingerprint.h"
#include "evidence/pack.h"
#include "evidence/replay.h"
#include "evidence/sha256.h"
#include "emit/json.h"
#include "emit/push.h"
#include "judge/verdict.h"
#include "pipeline/frame.h"
#include "kernel/gemm.h"
#include "kernel/vit.h"
#include "kernel/vit_load.h"
#include "kernel/weights.h"
#include "image/image.h"
#include "image/normalize.h"
#include "image/resize.h"
#include "ingest/reader.h"
#include "judge/template.h"
#include "judge/rules.h"

/* 冷启动竞技场放在静态区：地址固定，便于把“对齐导致的 SIMD 分支差异”彻底排除 */
/* 竞技场总容量。旧值 64MB 是按 1080p JPEG 估的；客户样品是 1216x2160 的 8 位 BMP，
 * 光 RGB 就要 7.9MB，加裁切缓冲与缩放暂存后 64MB 的 frames 区（6.4MB）直接不够。
 * 目标机是客户 x86-64 主机，不是相机端，192MB 静态内存换“不因分辨率换代码”。 */
static AICAM_ALIGNED(64) unsigned char g_arena_mem[192u * 1024u * 1024u];
/* 证据包是否只存帧摘要（B-09 容量口径）：命令行 --pack-light 显式指定 */
static int g_pack_light = 0;
/* B-08 的滚动策略：默认全关（删文件必须显式授权） */
static int g_pack_keep = 0;
static int g_pack_max_mb = 0;

/* D-01 推送出口：不默认打开。客户没给接收端时，记录只落本地，不发任何东西。 */
static char               g_push_url[AICAM_PUSH_PATH_CAP + 64];
static char               g_spool_dir[AICAM_PUSH_PATH_CAP];
static aicam_push_target  g_push_target;
static int                g_push_on = 0;
static int                g_push_timeout_ms = 3000;
static int                g_push_sent = 0;
static int                g_push_buffered = 0;
static int                g_push_error_shown = 0;

/* D-04 降级策略：坏帧不阻塞产线。默认关——批量复核要么整批有结论，要么明确失败；
 * 服务化场景显式打开，单帧坏图只跳过该帧，后续帧照常出结论。 */
static int g_skip_bad = 0;

static void push_record(const char *json);

/* B-05：本次运行的权重指纹（权重文件全部字节的 SHA-256）。
 * 空串表示"这次调用没有权重"，记录里就不出现 weight_sha256 字段。 */
static char g_weight_hex[AICAM_FP_HEX_BUF];

/* B-06：环境指纹只在出证据时用，采集一次缓存住——每帧读一遍 /proc/cpuinfo 没有意义 */
static aicam_env g_env;
static char      g_env_text[AICAM_ENV_TEXT_CAP];
static int       g_env_ready = 0;

static void ensure_env_text(void)
{
    aicam_cpu_info cpu;

    if (g_env_ready) {
        return;
    }
    aicam_env_collect(&g_env);
    aicam_cpu_probe(&cpu);
    if (aicam_env_format(&g_env, &cpu, aicam_cpu_count(), sizeof g_arena_mem, g_env_text,
                         sizeof g_env_text) != AICAM_OK) {
        (void)snprintf(g_env_text, sizeof g_env_text, "env : unavailable\n");
    }
    g_env_ready = 1;
}

typedef struct {
    const char *name;
    unsigned    permille; /* 按千分比切分，占位值，待按 V3.0 表 5-3 预算替换 */
} zone_spec;

static const zone_spec ZONES[4] = {
    /* 权重区留 76.8MB（容器整份进区，偏大可换 mmap 通道）；帧区 57.6MB 覆盖
     * 4K RGB（24.8MB）加同尺寸裁切缓冲；激活区 48MB 覆盖整塔中间张量。 */
    { "weights",     300u },
    { "activations", 200u },
    { "frames",      450u },
    { "evidence",     50u }
};

/* 竞技场与四区切分是每个子命令的共同起点 */
static int prep_zones(aicam_arena *root, aicam_arena zones[4]);

static int cmd_fingerprint(const char *wpath)
{
    aicam_cpu_info cpu;
    int cpus = aicam_cpu_count();

    aicam_cpu_probe(&cpu);
    printf("cpu_count      : %d\n", cpus);
    printf("current_cpu    : %d\n", aicam_current_cpu());
    printf("avx2           : %d\n", cpu.has_avx2);
    printf("fma            : %d\n", cpu.has_fma);
    printf("f16c           : %d\n", cpu.has_f16c);
    printf("avx512f        : %d\n", cpu.has_avx512f);
    printf("ymm_state      : %d\n", cpu.ymm_state_enabled);
    printf("arena_bytes    : %zu\n", sizeof g_arena_mem);
    /* B-06：环境指纹的同一份正文也进证据包（env.txt），两处口径一致 */
    ensure_env_text();
    printf("env            :\n%s", g_env_text);
    if (wpath != NULL) {
        aicam_filemap wmap;
        aicam_status  st = aicam_filemap_open(wpath, &wmap);

        if (st != AICAM_OK) {
            fprintf(stderr, "读取权重失败: %s (%s)\n", wpath, aicam_status_str(st));
            return 3;
        }
        aicam_fp_hex(wmap.base, wmap.len, g_weight_hex);
        printf("weights        : %s\n", wpath);
        printf("weights_bytes  : %zu\n", wmap.len);
        printf("weight_sha256  : %s\n", g_weight_hex);
        (void)aicam_filemap_close(&wmap);
    }
    return 0;
}

static int cmd_selftest(void)
{
    aicam_arena root;
    aicam_arena sub[4];
    size_t total = sizeof g_arena_mem;
    size_t i;
    size_t used_after = 0;
    aicam_ns t0;
    aicam_ns t1;

    if (aicam_cpu_require() != AICAM_OK) {
        fprintf(stderr, "FATAL: 当前 CPU 不满足 AVX2/FMA/F16C/YMM 最低要求，拒绝启动\n");
        return 2;
    }

    if (aicam_arena_init(&root, g_arena_mem, total) != AICAM_OK) {
        fprintf(stderr, "FATAL: 竞技场初始化失败\n");
        return 2;
    }

    for (i = 0; i < 4u; i++) {
        size_t bytes = total / 1000u * (size_t)ZONES[i].permille;
        aicam_status st = aicam_arena_sub(&root, bytes, &sub[i]);
        if (st != AICAM_OK) {
            fprintf(stderr, "FATAL: 子区 %s 切分失败 (%s)\n", ZONES[i].name, aicam_status_str(st));
            return 2;
        }
        printf("zone %-12s base=%p bytes=%zu\n", ZONES[i].name, (void *)sub[i].base, sub[i].size);
    }

    used_after = aicam_arena_used(&root);
    printf("arena used     : %zu / %zu bytes\n", used_after, root.size);
    printf("high_water     : %zu\n", aicam_arena_high_water(&root));

    if (aicam_pin_cpu(0) == AICAM_OK) {
        printf("pin            : cpu0 ok, now on cpu %d\n", aicam_current_cpu());
    } else {
        printf("pin            : skipped (无权限或平台不支持，仅影响时延不影响结论)\n");
    }

    t0 = aicam_now_ns();
    t1 = aicam_now_ns();
    printf("clock delta    : %.3f ms\n", aicam_ns_to_ms(t1 - t0));
    printf("selftest       : ok\n");
    return 0;
}

static int cmd_decode(const char *path)
{
    aicam_arena root;
    aicam_arena zones[4];
    uint8_t    *raw = NULL;
    size_t      raw_len = 0;
    uint8_t    *rgb = NULL;
    int         w = 0;
    int         h = 0;
    uint64_t    sum = 0;
    aicam_ns    t0;
    aicam_ns    t1;
    aicam_status st;

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    /* 帧缓冲与证据区都从这里切，进帧不碰 weights 区 */
    (void)zones[0];

    st = aicam_read_file_arena(&zones[2], path, &raw, &raw_len);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取失败: %s (%s)\n", path, aicam_status_str(st));
        return 3;
    }
    printf("file           : %s\n", path);
    printf("bytes          : %zu\n", raw_len);

    t0 = aicam_now_ns();
    st = aicam_image_decode_rgb(&zones[2], raw, raw_len, &rgb, &w, &h);
    t1 = aicam_now_ns();
    if (st != AICAM_OK) {
        fprintf(stderr, "解码失败 (%s)\n", aicam_status_str(st));
        return 4;
    }
    /* 帧摘要走统一口径（evidence/digest.c 的 byte 版），不再在 CLI 里自造一份哈希 */
    sum = aicam_digest_bytes(rgb, (size_t)w * (size_t)h * 3u);
    printf("size           : %d x %d\n", w, h);
    printf("rgb_bytes      : %zu\n", (size_t)w * (size_t)h * 3u);
    printf("decode_ms      : %.3f\n", aicam_ns_to_ms(t1 - t0));
    printf("fnv1a64        : %016llx\n", (unsigned long long)sum);
    printf("arena_used     : %zu / %zu\n", aicam_arena_used(&root), root.size);
    return 0;
}

static int prep_zones(aicam_arena *root, aicam_arena zones[4])
{
    size_t i;

    if (aicam_arena_init(root, g_arena_mem, sizeof g_arena_mem) != AICAM_OK) {
        fprintf(stderr, "FATAL: 竞技场初始化失败\n");
        return 2;
    }
    for (i = 0; i < 4u; i++) {
        size_t bytes = root->size / 1000u * (size_t)ZONES[i].permille;
        if (aicam_arena_sub(root, bytes, &zones[i]) != AICAM_OK) {
            fprintf(stderr, "FATAL: 子区切分失败\n");
            return 2;
        }
    }
    return 0;
}

static int cmd_prep(const char *path, int tw, int th)
{
    aicam_arena root;
    aicam_arena zones[4];
    uint8_t    *raw = NULL;
    size_t      raw_len = 0;
    uint8_t    *rgb = NULL;
    uint8_t    *small = NULL;
    float      *chw = NULL;
    int         w = 0;
    int         h = 0;
    aicam_status st;
    aicam_ns    t0;
    aicam_ns    t1;
    float       vmin = 0.0f;
    float       vmax = 0.0f;
    uint64_t    sum = 14695981039346656037ull;   /* FNV-1a 64 规范基值 */
    size_t      i;
    size_t      total;

    if (tw <= 0 || th <= 0 || tw > 4096 || th > 4096) {
        fprintf(stderr, "目标尺寸非法: %dx%d\n", tw, th);
        return 1;
    }
    if (prep_zones(&root, zones) != 0) {
        return 2;
    }

    st = aicam_read_file_arena(&zones[2], path, &raw, &raw_len);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取失败: %s (%s)\n", path, aicam_status_str(st));
        return 3;
    }

    t0 = aicam_now_ns();
    st = aicam_image_decode_rgb(&zones[2], raw, raw_len, &rgb, &w, &h);
    if (st != AICAM_OK) {
        fprintf(stderr, "解码失败 (%s)\n", aicam_status_str(st));
        return 4;
    }
    small = (uint8_t *)aicam_arena_alloc(&zones[2], (size_t)tw * (size_t)th * 3u, 64u);
    chw = (float *)aicam_arena_alloc(&zones[2], (size_t)tw * (size_t)th * 3u * sizeof(float), 64u);
    if (small == NULL || chw == NULL) {
        fprintf(stderr, "帧区不足 %dx%d\n", tw, th);
        return 5;
    }
    st = aicam_resize_bilinear(rgb, w, h, w, small, tw, th, tw);
    if (st == AICAM_OK) {
        st = aicam_normalize_chw(small, tw, th, &AICAM_NORM_CLIP, chw);
    }
    t1 = aicam_now_ns();
    if (st != AICAM_OK) {
        fprintf(stderr, "预处理失败 (%s)\n", aicam_status_str(st));
        return 6;
    }

    total = (size_t)tw * (size_t)th * 3u;
    vmin = chw[0];
    vmax = chw[0];
    for (i = 0; i < total; i++) {
        uint32_t bits;
        if (chw[i] < vmin) { vmin = chw[i]; }
        if (chw[i] > vmax) { vmax = chw[i]; }
        /* 用 float 的位模式做哈希：归一化结果的微小差异也要能被看见 */
        (void)memcpy(&bits, &chw[i], sizeof bits);
        sum = (sum ^ (uint64_t)bits) * 1099511628211ull;
    }

    printf("file           : %s\n", path);
    printf("src_size       : %d x %d\n", w, h);
    printf("dst_size       : %d x %d\n", tw, th);
    printf("norm           : clip (mean 0.4815/0.4578/0.4082)\n");
    printf("prep_ms        : %.3f\n", aicam_ns_to_ms(t1 - t0));
    printf("chw_values     : %zu\n", total);
    printf("range          : %.9g .. %.9g\n", (double)vmin, (double)vmax);
    printf("chw_fnv1a64    : %016llx\n", (unsigned long long)sum);
    printf("arena_used     : %zu / %zu\n", aicam_arena_used(&root), root.size);
    return 0;
}

/* 帧摘要：解码 → 取 RGB 张量 → 缩放归一化 → CHW 张量，逐层串成链。
 * 这条链就是"同一张图在同一份实现下必得同一指纹"的凭据，也是 B-04 的落地形态。 */
/* 取帧→解码→缩放归一化→摘要，digest 子命令与 evidence 子命令共用这一段。
 * 竞技场由调用方持有：证据包要在同一份内存里继续读原帧，不能重建竞技场。 */
static int frame_digest(const char *path, int tw, int th, aicam_arena *root,
                        aicam_arena zones[4], uint8_t **raw_out, size_t *raw_len_out,
                        aicam_digest *dig, int *srcw, int *srch)
{
    uint8_t    *raw = NULL;
    size_t      raw_len = 0;
    uint8_t    *rgb = NULL;
    int         w = 0;
    int         h = 0;
    uint8_t    *small = NULL;
    float      *chw = NULL;
    aicam_tensor t_rgb;
    aicam_tensor t_chw;
    aicam_status st;
    size_t      i;
    int         dims_rgb[3];
    int         dims_chw[3];

    if (prep_zones(root, zones) != 0) {
        return 2;
    }
    st = aicam_read_file_arena(&zones[2], path, &raw, &raw_len);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取失败: %s (%s)\n", path, aicam_status_str(st));
        return 3;
    }
    st = aicam_image_decode_rgb(&zones[2], raw, raw_len, &rgb, &w, &h);
    if (st != AICAM_OK) {
        fprintf(stderr, "解码失败 (%s)\n", aicam_status_str(st));
        return 4;
    }

    /* RGB 以 f32 张量参与摘要：摘要的口径是"值"，不是"存储宽度" */
    dims_rgb[0] = 3;
    dims_rgb[1] = h;
    dims_rgb[2] = w;
    {
        float *p;
        size_t n = (size_t)3u * (size_t)h * (size_t)w;
        st = aicam_tensor_alloc(&zones[2], AICAM_DT_F32, 3, dims_rgb, &t_rgb);
        if (st != AICAM_OK) {
            fprintf(stderr, "张量分配失败 (%s)\n", aicam_status_str(st));
            return 5;
        }
        p = (float *)t_rgb.data;
        for (i = 0; i < n; i++) {
            p[i] = (float)rgb[i];
        }
    }

    small = (uint8_t *)aicam_arena_alloc(&zones[2], (size_t)tw * (size_t)th * 3u, 64u);
    chw = (float *)aicam_arena_alloc(&zones[2], (size_t)tw * (size_t)th * 3u * sizeof(float), 64u);
    if (small == NULL || chw == NULL) {
        fprintf(stderr, "帧区不足 %dx%d\n", tw, th);
        return 5;
    }
    st = aicam_resize_bilinear(rgb, w, h, w, small, tw, th, tw);
    if (st == AICAM_OK) {
        st = aicam_normalize_chw(small, tw, th, &AICAM_NORM_CLIP, chw);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "预处理失败 (%s)\n", aicam_status_str(st));
        return 6;
    }
    dims_chw[0] = 3;
    dims_chw[1] = th;
    dims_chw[2] = tw;
    t_chw.dt = AICAM_DT_F32;
    t_chw.ndim = 3;
    t_chw.dim[0] = dims_chw[0];
    t_chw.dim[1] = dims_chw[1];
    t_chw.dim[2] = dims_chw[2];
    t_chw.dim[3] = 0;
    t_chw.count = (size_t)3u * (size_t)th * (size_t)tw;
    t_chw.data = chw;

    st = aicam_digest_init(&zones[2], 16, dig);
    if (st == AICAM_OK) {
        st = aicam_digest_add(dig, "frame.rgb", &t_rgb);
    }
    if (st == AICAM_OK) {
        st = aicam_digest_add(dig, "frame.chw", &t_chw);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "摘要失败 (%s)\n", aicam_status_str(st));
        return 7;
    }

    *raw_out = raw;
    *raw_len_out = raw_len;
    *srcw = w;
    *srch = h;
    return 0;
}

static int cmd_digest(const char *path, int tw, int th)
{
    aicam_arena root;
    aicam_arena zones[4];
    uint8_t    *raw = NULL;
    size_t      raw_len = 0;
    aicam_digest dig;
    int         w = 0;
    int         h = 0;
    int         rc;
    int         r = frame_digest(path, tw, th, &root, zones, &raw, &raw_len, &dig, &w, &h);

    (void)raw;
    (void)raw_len;
    if (r != 0) {
        return r;
    }

    printf("file           : %s\n", path);
    printf("src_size       : %d x %d\n", w, h);
    printf("dst_size       : %d x %d\n", tw, th);
    for (rc = 0; rc < dig.count; rc++) {
        const aicam_digest_rec *r2 = aicam_digest_at(&dig, rc);
        printf("layer %-12s %016llx\n", r2->name, (unsigned long long)r2->tensor_hash);
    }
    printf("chain          : %016llx\n", (unsigned long long)aicam_digest_chain(&dig));
    return 0;
}

/* B-06：把一个帧的全部可审计材料装进单个文件，别人只需这一个包就能验 */
static int cmd_evidence(const char *path, int tw, int th, const char *out_path)
{
    uint8_t      *raw = NULL;
    size_t        raw_len = 0;
    aicam_digest  dig;
    int           w = 0;
    int           h = 0;
    aicam_arena   root;
    aicam_arena   zones[4];
    uint8_t      *pack_mem = NULL;
    aicam_pack    pack;
    uint8_t       manifest[32];
    uint8_t       file_digest[32];
    char          rec[192];
    size_t        i;
    FILE         *fp;
    int           r;

    r = frame_digest(path, tw, th, &root, zones, &raw, &raw_len, &dig, &w, &h);
    if (r != 0) {
        return r;
    }

    /* 证据区放包体：按原文帧大小 + 记录留出余量，不够时明确报 NOMEM */
    pack_mem = (uint8_t *)aicam_arena_alloc(&zones[3], 512u + raw_len + 256u, 8u);
    if (pack_mem == NULL) {
        fprintf(stderr, "证据区不足，无法装包（需要 %zu 字节）\n", raw_len + 768u);
        return 8;
    }
    if (aicam_pack_init(&pack, pack_mem, 512u + raw_len + 256u) != AICAM_OK) {
        return 8;
    }
    /* 1) 原帧字节：重放时不需要再向任何人索取原始文件 */
    if (aicam_pack_add(&pack, "frame.jpg", raw, raw_len) != AICAM_OK) {
        return 8;
    }
    /* 2) 摘要链记录：逐层写，让人能一眼看到断在哪层 */
    {
        size_t used = 0u;
        int    k;
        for (k = 0; k < dig.count && used + 64u < sizeof rec; k++) {
            const aicam_digest_rec *dr = aicam_digest_at(&dig, k);
            (void)snprintf(rec + used, sizeof rec - used, "layer %-12s %016llx\n", dr->name,
                           (unsigned long long)dr->tensor_hash);
            used += strlen(rec + used);
        }
        (void)snprintf(rec + used, sizeof rec - used, "chain          %016llx\n",
                       (unsigned long long)aicam_digest_chain(&dig));
        used += strlen(rec + used);
        if (aicam_pack_add(&pack, "digest.txt", (const uint8_t *)rec, used) != AICAM_OK) {
            return 8;
        }
    }
    /* 3) 预处理口径：没有它，别人算出来的摘要对不上 */
    (void)snprintf(rec, sizeof rec,
                   "src=%dx%d dst=%dx%d resize=bilinear-halfpixel norm=clip mean=%.8f,%.8f,%.8f std=%.8f,%.8f,%.8f\n",
                   w, h, tw, th, (double)AICAM_NORM_CLIP.mean[0], (double)AICAM_NORM_CLIP.mean[1],
                   (double)AICAM_NORM_CLIP.mean[2], (double)AICAM_NORM_CLIP.std[0],
                   (double)AICAM_NORM_CLIP.std[1], (double)AICAM_NORM_CLIP.std[2]);
    if (aicam_pack_add(&pack, "prep.txt", (const uint8_t *)rec, strlen(rec)) != AICAM_OK) {
        return 8;
    }

    if (aicam_pack_finish(&pack, manifest) != AICAM_OK) {
        return 8;
    }
    aicam_sha256(aicam_pack_data(&pack), aicam_pack_size(&pack), file_digest);

    fp = fopen(out_path, "wb");
    if (fp == NULL) {
        fprintf(stderr, "无法写入 %s\n", out_path);
        return 9;
    }
    i = fwrite(aicam_pack_data(&pack), 1u, aicam_pack_size(&pack), fp);
    (void)fclose(fp);
    if (i != aicam_pack_size(&pack)) {
        fprintf(stderr, "写入不完整: %zu / %zu\n", i, aicam_pack_size(&pack));
        return 9;
    }

    printf("out            : %s\n", out_path);
    printf("entries        : %d\n", aicam_pack_count(&pack));
    printf("bytes          : %zu\n", aicam_pack_size(&pack));
    printf("manifest       : ");
    for (i = 0; i < 32u; i++) {
        printf("%02x", manifest[i]);
    }
    printf("\n");
    printf("file_sha256    : ");
    for (i = 0; i < 32u; i++) {
        printf("%02x", file_digest[i]);
    }
    printf("\n");
    return 0;
}

/* 收到包的人跑这一条：不信任任何字段，只按字节重算 */
/* 校验单份包（调用方已切好区）。quiet=0 打详细字段，quiet=1 只打一行。
 * light 回填：1 轻包 / 0 全包 / -1 判不出（头部就不对时无法判断，不能猜）。 */
static int verify_file_zone(aicam_arena *mem, const char *path, int quiet, int *light)
{
    uint8_t     *buf = NULL;
    size_t       len = 0;
    aicam_status st;
    int          count = 0;
    int          bad = -1;
    uint8_t      manifest[32];
    size_t       i;
    const uint8_t *d = NULL;
    size_t        n = 0;

    if (light != NULL) {
        *light = -1;
    }
    st = aicam_read_file_arena(mem, path, &buf, &len);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取失败: %s (%s)\n", path, aicam_status_str(st));
        return 3;
    }
    st = aicam_pack_verify(buf, len, &count, manifest, &bad);

    if (!quiet) {
        printf("file           : %s\n", path);
        printf("bytes          : %zu\n", len);
    }
    if (st != AICAM_OK) {
        if (!quiet) {
            if (bad >= 0) {
                printf("result         : BAD entry #%d\n", bad);
            } else {
                printf("result         : BAD header/manifest\n");
            }
            printf("status         : %s\n", aicam_status_str(st));
        }
        return 10;
    }
    /* 已通过校验才可以按名取条目——顺序是有意的（先证完整性，再判轻/全） */
    if (light != NULL) {
        if (aicam_pack_get(buf, len, "frame.jpg", &d, &n) == AICAM_OK) {
            *light = 0;
        } else if (aicam_pack_get(buf, len, "frame.sha256", &d, &n) == AICAM_OK) {
            *light = 1;
        }
    }
    if (!quiet) {
        printf("entries        : %d\n", count);
        printf("manifest       : ");
        for (i = 0; i < 32u; i++) {
            printf("%02x", manifest[i]);
        }
        printf("\nresult         : OK\n");
    }
    return 0;
}

/* --verify <包|目录>
 *
 * 目录模式是审计递交时真正会用到的形态：一次交几十份包，评审要的是"逐份通过 + 汇总"，
 * 不是一份一份地下命令。判据不变（逐条摘要 + manifest），只是把结果收敛成一行一份。 */
static int cmd_verify(const char *path)
{
    aicam_arena       root;
    aicam_arena       zones[4];
    aicam_dir_reader  dr;
    aicam_arena       name_zone;
    aicam_arena       pack_zone;
    struct stat       st_fs;
    int               ok_n = 0;
    int               bad_n = 0;
    int               full_n = 0;
    int               light_n = 0;
    int               unknown_n = 0;
    int               n = 0;
    int               rc = 0;

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    if (stat(path, &st_fs) != 0) {
        fprintf(stderr, "读不到路径: %s\n", path);
        return 3;
    }
    if (!S_ISDIR(st_fs.st_mode)) {
        return verify_file_zone(&zones[3], path, 0, NULL);
    }

    /* 名字数组放在帧区，不能放证据区：verify_file_zone 读包时就从证据区切缓冲区，
     * 两者同一块内存会把名字数组踩成包里的字节（踩出来是 "AICEVPK" 这种假文件名）。 */
    if (aicam_arena_init(&name_zone, zones[2].base, zones[2].size) != AICAM_OK) {
        fprintf(stderr, "目录校验：名字区初始化失败\n");
        return 2;
    }
    if (aicam_dir_open_ext(&dr, &name_zone, path, ".evp") != AICAM_OK) {
        fprintf(stderr, "目录里没有 .evp 证据包（或目录打不开）: %s\n", path);
        return 1;
    }
    n = aicam_dir_count(&dr);
    printf("dir            : %s\n", path);
    {
        const char *nm;

        while ((nm = aicam_dir_next(&dr)) != NULL) {
            char  pbuf[768];
            int   light = -1;
            int   one;

            (void)snprintf(pbuf, sizeof pbuf, "%s/%s", path, nm);
            (void)aicam_arena_init(&pack_zone, zones[3].base, zones[3].size);
            one = verify_file_zone(&pack_zone, pbuf, 1, &light);
            if (one == 0) {
                ok_n++;
                if (light == 1) {
                    printf("OK             : %s (轻包)\n", nm);
                    light_n++;
                } else if (light == 0) {
                    printf("OK             : %s\n", nm);
                    full_n++;
                } else {
                    printf("OK             : %s (判不出轻/全)\n", nm);
                    unknown_n++;
                }
            } else {
                bad_n++;
                printf("BAD            : %s (rc=%d)\n", nm, one);
                if (rc == 0) {
                    rc = one;   /* 保留第一处失败的具体原因，不在汇总里抹平成 10 */
                }
            }
        }
    }
    printf("packs          : %d 份（全包 %d / 轻包 %d / 判不出 %d）\n", n, full_n, light_n,
           unknown_n);
    printf("result         : %s（通过 %d / 不通过 %d）\n", bad_n == 0 ? "OK" : "BAD", ok_n, bad_n);
    if (bad_n == 0) {
        return 0;
    }
    /* 有坏包时返回具体的失败码（10 坏条目、3 读不了）：审计脚本按码分流 */
    return (rc == 0) ? 10 : rc;
}

/* GEMM 基准（A-09 判据的后半句：提速三成且结果不变）
 *
 * 参考版与 AVX2 版跑同一组矩阵，先逐位比对（逐字节相同才算"结果不变"），再比耗时。
 * 只报实测，不报"理论加速"：提速比例完全取决于这台机器的缓存与频率，
 * 写死一个数就成了拿别人的机器替自己背书。 */
static int cmd_bench_gemm(int m, int k, int n, int iters)
{
    aicam_arena root;
    aicam_arena zones[4];
    float      *a = NULL;
    float      *b = NULL;
    float      *c1 = NULL;
    float      *c2 = NULL;
    size_t      bytes;
    int         i;
    int         j;
    aicam_ns    t0;
    aicam_ns    t1;
    double      ms_ref;
    double      ms_avx;
    aicam_status st;

    if (m <= 0 || k <= 0 || n <= 0 || iters <= 0 || iters > 10000) {
        fprintf(stderr, "基准参数无效：M/K/N 需为正，迭代 1–10000\n");
        return 1;
    }
    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    bytes = (size_t)m * (size_t)k + (size_t)k * (size_t)n
            + 2u * (size_t)m * (size_t)n;
    if (bytes > zones[1].size / sizeof(float)) {
        fprintf(stderr, "矩阵太大：激活区装不下 %d×%d / %d×%d\n", m, k, k, n);
        return 5;
    }
    a = (float *)aicam_arena_alloc(&zones[1], (size_t)m * (size_t)k * sizeof(float), 64u);
    b = (float *)aicam_arena_alloc(&zones[1], (size_t)k * (size_t)n * sizeof(float), 64u);
    c1 = (float *)aicam_arena_alloc(&zones[1], (size_t)m * (size_t)n * sizeof(float), 64u);
    c2 = (float *)aicam_arena_alloc(&zones[1], (size_t)m * (size_t)n * sizeof(float), 64u);
    if (a == NULL || b == NULL || c1 == NULL || c2 == NULL) {
        fprintf(stderr, "激活区不足\n");
        return 5;
    }
    /* 固定数据，不用随机源：判定路径之外也不引入"每次跑不一样"的输入 */
    for (i = 0; i < m * k; i++) {
        a[i] = (float)((i % 17) - 8) / 8.0f;
    }
    for (i = 0; i < k * n; i++) {
        b[i] = (float)((i % 11) - 5) / 5.0f;
    }

    t0 = aicam_now_ns();
    for (j = 0; j < iters; j++) {
        st = aicam_gemm_f32(a, m, k, b, n, c1);
        if (st != AICAM_OK) {
            fprintf(stderr, "参考 GEMM 失败 (%s)\n", aicam_status_str(st));
            return 7;
        }
    }
    t1 = aicam_now_ns();
    ms_ref = aicam_ns_to_ms(t1 - t0);

    st = aicam_gemm_f32_avx2(a, m, k, b, n, c2);
    if (st != AICAM_OK) {
        fprintf(stderr, "AVX2 GEMM 不可用 (%s)：本机没有 AVX2，不拿参考实现冒充优化路径\n",
                aicam_status_str(st));
        return 7;
    }
    if (memcmp(c1, c2, (size_t)m * (size_t)n * sizeof(float)) != 0) {
        fprintf(stderr, "两条路径结果不同：AVX2 优化不得改变数值\n");
        return 8;
    }
    t0 = aicam_now_ns();
    for (j = 0; j < iters; j++) {
        st = aicam_gemm_f32_avx2(a, m, k, b, n, c2);
        if (st != AICAM_OK) {
            return 7;
        }
    }
    t1 = aicam_now_ns();
    ms_avx = aicam_ns_to_ms(t1 - t0);

    printf("matrix         : %d×%d × %d×%d, %d 次\n", m, k, k, n, iters);
    printf("ref            : %.3f ms/次\n", ms_ref / (double)iters);
    printf("avx2           : %.3f ms/次\n", ms_avx / (double)iters);
    if (ms_avx > 0.0) {
        printf("speedup        : %.2fx\n", ms_ref / ms_avx);
    }
    printf("bit_identical  : yes（逐字节相同，不设容差）\n");
    return 0;
}

/* 一对包的对拍（不打印逐项，只回填报告）。quiet 由目录模式决定。
 * 返回 0 表示"比完了"（一致与否看 r->all_same）；-3 读不了、-10 包不成立或轻/全混比。 */
static int diff_one(aicam_arena zones[4], const char *pa, const char *pb, int quiet,
                    aicam_diff_report *r)
{
    uint8_t     *a = NULL;
    uint8_t     *b = NULL;
    size_t       alen = 0;
    size_t       blen = 0;
    uint8_t      man[32];
    int          count = 0;
    int          bad = -1;
    aicam_status st;

    st = aicam_read_file_arena(&zones[3], pa, &a, &alen);
    if (st == AICAM_OK) {
        st = aicam_read_file_arena(&zones[3], pb, &b, &blen);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "读取证据包失败 (%s)：%s\n", aicam_status_str(st),
                (a == NULL) ? pa : pb);
        return -3;
    }
    st = aicam_pack_verify(a, alen, &count, man, &bad);
    if (st == AICAM_OK) {
        st = aicam_pack_verify(b, blen, &count, man, &bad);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "证据包校验失败（%s）：坏包先修，不做半个包的比对\n",
                aicam_status_str(st));
        return -10;
    }
    /* 轻包（只有 frame.sha256）与全包（有 frame.jpg）不是同一种东西：前者没有原帧，
     * 逐字节比 frame.jpg 只会得到一句"格式不符"，看的人不知道是自己拿错了包。 */
    {
        const uint8_t *tmp = NULL;
        size_t         tn = 0;
        int a_light = (aicam_pack_get(a, alen, "frame.jpg", &tmp, &tn) != AICAM_OK);
        int b_light = (aicam_pack_get(b, blen, "frame.jpg", &tmp, &tn) != AICAM_OK);

        if (a_light != b_light) {
            fprintf(stderr,
                    "两个包不是同一种包：%s 是轻包（只有 frame.sha256，没有原帧），%s 是全包。"
                    "轻包只能核完整性，不能与全包逐项对拍。\n",
                    a_light ? pa : pb, a_light ? pb : pa);
            return -10;
        }
    }
    st = aicam_diff_packs(a, alen, b, blen, r);
    if (st != AICAM_OK) {
        if (!quiet) {
            fprintf(stderr, "对拍失败 (%s)\n", aicam_status_str(st));
        }
        return -10;
    }
    return 0;
}

/* 单份路径存在性判断：目录模式下用来发现"只在一边有包"。 */
static int file_exists(const char *path)
{
    struct stat st;

    return (stat(path, &st) == 0) ? 1 : 0;
}

/* 批对批对拍（C-03）：两个包目录按"帧名-条款"配对，逐对给出结论，缺包单独列出
 *
 * 客户现场的形态是"我们出的一批包"对"对方出的一批包"，不是两个单包。若只支持单包，
 * 复核人员要么写脚本配对（配错了会得出"全部差异"的假结论），要么抽样看几个——
 * 抽样看不出"第 87 帧开始偏了"这种问题，而这类问题恰恰是长跑才会暴露的。
 *
 * 配对键用文件名（它与包内 frame_id + rule_id 同源），不按序号：换批、重跑、补帧之后
 * 序号会变，文件名不会。
 */
static int cmd_diff_dirs(aicam_arena zones[4], const char *da, const char *db)
{
    aicam_arena      za;
    aicam_arena      zb;
    aicam_dir_reader ra;
    aicam_dir_reader rb;
    size_t           half;
    const char      *nm;
    int              pairs = 0;
    int              same = 0;
    int              diff = 0;
    int              missing = 0;
    int              err_n = 0;
    int              per_stage[8] = {0};
    int              i;

    /* 两个目录的名字数组各占帧区一半：读者在遍历时会持续分配名字，
     * 共用一个区会把对方的名字列表挤掉（表现为"少了几份包"）。 */
    half = zones[2].size / 2u;
    half -= half % 64u;
    if (half == 0u
        || aicam_arena_init(&za, zones[2].base, half) != AICAM_OK
        || aicam_arena_init(&zb, (uint8_t *)zones[2].base + half, half) != AICAM_OK) {
        fprintf(stderr, "批对拍：名字区初始化失败\n");
        return 10;
    }
    if (aicam_dir_open_ext(&ra, &za, da, ".evp") != AICAM_OK) {
        fprintf(stderr, "目录 A 里没有 .evp 证据包（或目录打不开）: %s\n", da);
        return 10;
    }
    if (aicam_dir_open_ext(&rb, &zb, db, ".evp") != AICAM_OK) {
        fprintf(stderr, "目录 B 里没有 .evp 证据包（或目录打不开）: %s\n", db);
        return 10;
    }

    printf("dir A          : %s (%d 份)\n", da, aicam_dir_count(&ra));
    printf("dir B          : %s (%d 份)\n", db, aicam_dir_count(&rb));

    /* 第一遍：A 的每份，去 B 找同名 */
    while ((nm = aicam_dir_next(&ra)) != NULL) {
        char  pa[768];
        char  pb[768];
        aicam_diff_report r;

        (void)snprintf(pa, sizeof pa, "%s/%s", da, nm);
        (void)snprintf(pb, sizeof pb, "%s/%s", db, nm);
        if (!file_exists(pb)) {
            printf("  [缺]   %s（只在 A 有）\n", nm);
            missing++;
            continue;
        }
        /* 对拍不留跨包状态：每对比完就重置证据区，否则几百份之后会因容量不足
         * 把"读不到包"错报成"包坏了" */
        aicam_arena_reset(&zones[3]);
        if (diff_one(zones, pa, pb, 1, &r) != 0) {
            printf("  [错误] %s（包不成立或轻/全混比）\n", nm);
            err_n++;
            continue;
        }
        pairs++;
        if (r.all_same) {
            same++;
            continue;
        }
        diff++;
        if ((int)r.stage >= 0 && (int)r.stage < 8) {
            per_stage[(int)r.stage]++;
        }
        printf("  [差异] %s → %s\n", nm, aicam_diff_stage_str(r.stage));
    }

    /* 第二遍：B 里有、A 里没有的 */
    while ((nm = aicam_dir_next(&rb)) != NULL) {
        char pa[768];

        (void)snprintf(pa, sizeof pa, "%s/%s", da, nm);
        if (!file_exists(pa)) {
            printf("  [缺]   %s（只在 B 有）\n", nm);
            missing++;
        }
    }

    printf("pairs          : %d 对（一致 %d / 差异 %d / 缺 %d / 错误 %d）\n", pairs, same, diff,
           missing, err_n);
    if (diff > 0) {
        printf("by stage       : ");
        for (i = 0; i < 8; i++) {
            if (per_stage[i] > 0) {
                printf("%s %d；", aicam_diff_stage_str((aicam_diff_stage)i), per_stage[i]);
            }
        }
        printf("\n");
    }
    if (err_n > 0) {
        printf("result         : 无法结论（%d 对包不成立）\n", err_n);
        return 10;
    }
    if (diff == 0 && missing == 0) {
        printf("result         : 两批逐对一致（%d 对）\n", pairs);
        return 0;
    }
    printf("result         : 不一致（一致 %d / 差异 %d / 缺 %d）\n", same, diff, missing);
    return 31;
}

/* 对拍（B-11）：两个证据包差在哪一阶段
 *
 * 不重算、不加载权重——它比对的是两份记录里的东西，所以能在没有模型文件的审计机上跑。
 * 客户问"你们判 OK，我们复算 NG，差在哪"时，这条命令给出第一处差异和它所属的阶段。
 * 参数给两个目录时进入批对批模式（C-03）。
 */
static int cmd_diff(const char *pa, const char *pb)
{
    aicam_arena       root;
    aicam_arena       zones[4];
    aicam_diff_report r;
    struct stat       sa;
    struct stat       sb;
    int               a_dir;
    int               b_dir;
    int               rc;
    int               i;

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    if (stat(pa, &sa) != 0 || stat(pb, &sb) != 0) {
        fprintf(stderr, "读不到路径：%s 或 %s\n", pa, pb);
        return 3;
    }
    a_dir = S_ISDIR(sa.st_mode) ? 1 : 0;
    b_dir = S_ISDIR(sb.st_mode) ? 1 : 0;
    if (a_dir || b_dir) {
        if (a_dir && b_dir) {
            return cmd_diff_dirs(zones, pa, pb);
        }
        fprintf(stderr, "一边是目录、一边是文件：%s 是%s。批对批要两边都是目录。\n",
                a_dir ? pa : pb, a_dir ? "目录" : "文件");
        return 10;
    }

    rc = diff_one(zones, pa, pb, 0, &r);
    if (rc == -3) {
        return 3;
    }
    if (rc != 0) {
        return 10;
    }
    printf("pack A         : %s\n", pa);
    printf("pack B         : %s\n", pb);
    for (i = 0; i < r.count; i++) {
        printf("  [%s] %-16s %s\n", r.items[i].ok ? "一致" : "差异", r.items[i].name,
               r.items[i].detail);
    }
    printf("stage          : %s\n", aicam_diff_stage_str(r.stage));
    if (r.all_same) {
        printf("result         : 两份证据包逐项一致\n");
        return 0;
    }
    printf("result         : 不一致，第一处差异落在「%s」阶段\n",
           aicam_diff_stage_str(r.stage));
    return 31;
}

/* 端到端：权重容器 + 一张图 → 视觉塔特征向量
 * 尺寸不来自命令行，来自容器里的 config：模型与分辨率一起冻结，不会两份文件对不上。
 * 取帧→解码→缩放→归一化→前向走 pipeline/frame.c 那一条，与 --judge/--replay 共用。 */
static int cmd_features(const char *wpath, const char *img_path, const aicam_roi *roi,
                        const char *roi_txt)
{
    aicam_arena    root;
    aicam_arena    zones[4];
    aicam_filemap  wmap;
    aicam_weights  w;
    aicam_vit      v;
    const char    *missing = NULL;
    aicam_status   st;
    uint8_t       *raw = NULL;
    size_t         raw_len = 0;
    float         *pooled = NULL;
    aicam_frame_io io;
    aicam_digest   dig;
    aicam_tensor   t_pool;
    int            i;

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    st = aicam_filemap_open(wpath, &wmap);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取权重失败: %s (%s)\n", wpath, aicam_status_str(st));
        return 3;
    }
    st = aicam_weights_load(&zones[0], wmap.base, wmap.len, &w);
    if (st != AICAM_OK) {
        fprintf(stderr, "权重容器无效 (%s)\n", aicam_status_str(st));
        return 4;
    }
    st = aicam_vit_load_auto(&zones[0], &w, &v, &missing);
    if (st != AICAM_OK) {
        fprintf(stderr, "装配失败: %s (%s)\n", missing != NULL ? missing : "-",
                aicam_status_str(st));
        return 5;
    }

    st = aicam_read_file_arena(&zones[2], img_path, &raw, &raw_len);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取图像失败: %s (%s)\n", img_path, aicam_status_str(st));
        return 3;
    }
    pooled = (float *)aicam_arena_alloc(&zones[1], (size_t)v.d_model * sizeof(float), 64u);
    if (pooled == NULL) {
        fprintf(stderr, "激活区不足：需要 %d 个 float\n", v.d_model);
        return 5;
    }
    (void)memset(&io, 0, sizeof io);
    st = aicam_frame_features_roi(&zones[2], &zones[1], &v, raw, raw_len, roi, pooled, &io);
    if (st != AICAM_OK) {
        fprintf(stderr, "取帧/预处理/前向失败 (%s)\n", aicam_status_str(st));
        return (st == AICAM_ERR_NOMEM) ? 5 : 7;
    }
    if (roi_txt != NULL) {
        printf("roi            : %s\n", roi_txt);
    }

    t_pool.dt = AICAM_DT_F32;
    t_pool.ndim = 1;
    t_pool.dim[0] = v.d_model;
    t_pool.dim[1] = 0;
    t_pool.dim[2] = 0;
    t_pool.dim[3] = 0;
    t_pool.count = (size_t)v.d_model;
    t_pool.data = pooled;
    st = aicam_digest_init(&zones[2], 4, &dig);
    if (st == AICAM_OK) {
        st = aicam_digest_add(&dig, "tower.pooled", &t_pool);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "摘要失败 (%s)\n", aicam_status_str(st));
        return 7;
    }

    printf("weights        : %s\n", wpath);
    printf("image          : %s (%dx%d)\n", img_path, io.img_w, io.img_h);
    printf("cfg            : patch=%d d=%d heads=%d layers=%d size=%dx%d\n", v.patch, v.d_model,
           v.n_heads, v.n_layers, v.w, v.h);
    printf("frame_hash     : %016llx\n", (unsigned long long)aicam_digest_bytes(io.rgb, io.rgb_count));
    printf("pooled[%d]     :", v.d_model);
    for (i = 0; i < v.d_model; i++) {
        /* %.9g：f32 的 9 位有效数字能把位模式原样还原，
         * 模板靠这一行冻结，少一位就会把 1e-7 的舍入差带进判定 */
        printf(" %.9g", (double)pooled[i]);
    }
    printf("\n");
    printf("pooled_hash    : %016llx\n",
           (unsigned long long)aicam_digest_at(&dig, 0)->tensor_hash);
    (void)aicam_filemap_close(&wmap);
    return 0;
}

/* 端到端判定：权重 + 模板 + 一帧 → 距离、结论、JSON 记录（可选）证据包
 * 结论方向写死"距离 >= 阈值 ⇒ NG"；阈值与条款号由人给，程序不猜。
 */
/* 端到端判定：权重 + 模板 + 一帧 → 距离、结论、JSON 记录（可选）证据包
 * 结论方向写死"距离 >= 阈值 ⇒ NG"；阈值与条款号由人给，程序不猜。
 * 与 --features 走同一条 pipeline，重放才可能一致。 */
 /* 规则编号要进文件名，先滤一遍：编号里可能出现 '/'（会把包写到别的目录）、空格、
 * 中文标点。只保留 [A-Za-z0-9._-]，其余换成 '_'；全是非法字符就给 "rule"。
 * 不直接拒绝这类编号：规则集允许任意编号，拒绝会把"编号不合我意"变成"判不了"。 */
static void make_pack_id(const char *id, char *out, size_t cap)
{
    size_t i;
    size_t n = 0u;

    if (cap == 0u) {
        return;
    }
    for (i = 0u; id[i] != '\0' && n + 1u < cap; i++) {
        char c = id[i];
        int  keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                    || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out[n++] = keep ? c : '_';
    }
    out[n] = '\0';
    if (n == 0u) {
        (void)snprintf(out, cap, "rule");
    }
}

/* 证据包的入参：一次出包要装的东西都属于"这一帧的这一条结论"。
 * 抽成结构而不是继续加形参：参数过十个之后，调用点错一个顺序编译器不会报
 * （都是指针/整数），而"包里少了一条"只有审计才会发现。 */
typedef struct {
    const uint8_t  *raw;
    size_t          raw_len;
    const float    *pooled;
    int             d_model;
    const uint64_t *trace;
    int             trace_n;
    const char     *json;
    const float    *tmpl;
    int             tmpl_len;
    const char     *timing;   /* 五段耗时文本（B-07），可 NULL */
} pack_req;

/* B-07：五段耗时写成文本。单位毫秒、三位小数——再细没有意义，
 * 定时器分辨率与调度抖动都比它大。顺序固定，便于脚本直接取第 N 行。 */
static void format_timing(char *out, size_t cap, double ingest_ms, double judge_ms,
                          const aicam_frame_io *io)
{
    (void)snprintf(out, cap,
                   "ingest : %.3f\n"
                   "decode : %.3f\n"
                   "prep : %.3f\n"
                   "forward : %.3f\n"
                   "judge : %.3f\n",
                   ingest_ms, io->ms_decode, io->ms_prep, io->ms_forward, judge_ms);
}

/* 写一份证据包：帧 + 特征 + 逐层指纹 + 结论 + 模板摘要 + 权重指纹 + 环境指纹 + 耗时。
 *
 * --judge / --rules / --batch 共用这一条通路。三处各写一份，迟早会出现"某一处少了一条"——
 * 而证据包少一条，对方的复核就会在"这条记录凭什么"上卡住。
 * 返回 0 成功；非 0 表示没写成（调用方按 9 号错误处理）。 */
static int emit_pack(aicam_arena *zone, const char *out_path, const pack_req *r)
{
    aicam_pack  pack;
    uint8_t     manifest[32];
    size_t      sz = 512u + r->raw_len + 2048u + (size_t)AICAM_TRACE_MAX * 24u + 128u
                     + 256u + AICAM_ENV_TEXT_CAP + 256u;
    size_t      fcap = (size_t)r->d_model * 16u + 2u;
    uint8_t    *pack_mem;
    char       *features;
    char       *trace_buf = NULL;
    char        tmpl_hex[80];
    char        weight_hex[80];
    size_t      fpos = 0u;
    FILE       *fp;
    size_t      written;
    int         i;

    pack_mem = (uint8_t *)aicam_arena_alloc(zone, sz, 8u);
    if (pack_mem == NULL || aicam_pack_init(&pack, pack_mem, sz) != AICAM_OK) {
        fprintf(stderr, "证据区不足，包未生成\n");
        return 9;
    }
    /* 特征按 %.9g 存全文：%.6f 会让复现器在 1e-7 量级上报差异，
     * 那点差异不是"重算不一致"，而是我们自己把记录写粗了 */
    features = (char *)aicam_arena_alloc(zone, fcap, 8u);
    if (features == NULL) {
        fprintf(stderr, "证据区不足，特征文本写不下\n");
        return 9;
    }
    if (g_pack_light) {
        /* 轻包：用帧的 SHA-256 代替原帧字节。只能证"这帧没被换过"，不能重跑前向 */
        uint8_t fdig[32];
        char    fhex[80];

        aicam_sha256((const void *)r->raw, r->raw_len, fdig);
        for (i = 0; i < 32; i++) {
            (void)snprintf(fhex + (size_t)i * 2u, 3u, "%02x", fdig[i]);
        }
        fhex[64] = '\n';
        fhex[65] = '\0';
        if (aicam_pack_add(&pack, "frame.sha256", (const uint8_t *)fhex, 65u) != AICAM_OK) {
            return 9;
        }
    } else if (aicam_pack_add(&pack, "frame.jpg", r->raw, r->raw_len) != AICAM_OK) {
        return 9;
    }
    for (i = 0; i < r->d_model; i++) {
        int n = snprintf(features + fpos, fcap - fpos, "%.9g\n", (double)r->pooled[i]);
        if (n <= 0 || (size_t)n >= fcap - fpos) {
            return 9;
        }
        fpos += (size_t)n;
    }
    if (aicam_pack_add(&pack, "features.txt", (const uint8_t *)features, fpos) != AICAM_OK) {
        return 9;
    }
    /* 逐层指纹：让"两台机器差在哪"能直接落到第几层，而不是只知道"前向不一样"。
     * 与 features.txt 一样是记录，不参与判定；缺这一条的老包照样能对拍。 */
    if (r->trace != NULL && r->trace_n > 0) {
        size_t tpos = 0u;

        trace_buf = (char *)aicam_arena_alloc(zone, (size_t)AICAM_TRACE_MAX * 24u, 8u);
        if (trace_buf == NULL) {
            return 9;
        }
        for (i = 0; i < r->trace_n; i++) {
            int n = snprintf(trace_buf + tpos, (size_t)AICAM_TRACE_MAX * 24u - tpos,
                             "%02d %016llx\n", i, (unsigned long long)r->trace[i]);
            if (n <= 0 || (size_t)n >= (size_t)AICAM_TRACE_MAX * 24u - tpos) {
                return 9;
            }
            tpos += (size_t)n;
        }
        if (aicam_pack_add(&pack, "trace.txt", (const uint8_t *)trace_buf, tpos) != AICAM_OK) {
            return 9;
        }
    }
    if (aicam_pack_add(&pack, "decision.json", (const uint8_t *)r->json, strlen(r->json))
        != AICAM_OK) {
        return 9;
    }
    aicam_sha256((const void *)r->tmpl, (size_t)r->tmpl_len * sizeof(float), manifest);
    for (i = 0; i < 32; i++) {
        (void)snprintf(tmpl_hex + (size_t)i * 2u, 3u, "%02x", manifest[i]);
    }
    tmpl_hex[64] = '\n';
    tmpl_hex[65] = '\0';
    if (aicam_pack_add(&pack, "template.sha256", (const uint8_t *)tmpl_hex, 65u) != AICAM_OK) {
        return 9;
    }
    /* B-05：权重指纹进包。它是"这份结论绑定的是哪一份权重"的唯一凭据；
     * 复现器拿它跟手上的权重文件比，比"重算出来不一样"更早给出结论。 */
    if (g_weight_hex[0] != '\0') {
        (void)memcpy(weight_hex, g_weight_hex, 64u);
        weight_hex[64] = '\n';
        weight_hex[65] = '\0';
        if (aicam_pack_add(&pack, "weights.sha256", (const uint8_t *)weight_hex, 65u)
            != AICAM_OK) {
            return 9;
        }
    }
    /* B-06：环境指纹。跨机差异先看它，再看 trace.txt 的层号 */
    ensure_env_text();
    if (aicam_pack_add(&pack, "env.txt", (const uint8_t *)g_env_text, strlen(g_env_text))
        != AICAM_OK) {
        return 9;
    }
    /* B-07：五段耗时。只记录，不参与判定；同一帧两次出包时间不同，结论必须相同 */
    if (r->timing != NULL) {
        if (aicam_pack_add(&pack, "timing.txt", (const uint8_t *)r->timing,
                           strlen(r->timing)) != AICAM_OK) {
            return 9;
        }
    }
    if (aicam_pack_finish(&pack, manifest) != AICAM_OK) {
        return 9;
    }
    fp = fopen(out_path, "wb");
    if (fp == NULL) {
        fprintf(stderr, "无法写入 %s（%s）\n", out_path,
                (errno == ENOSPC) ? "磁盘已满" : "打开失败");
        return 9;
    }
    written = fwrite(aicam_pack_data(&pack), 1u, aicam_pack_size(&pack), fp);
    (void)fclose(fp);
    if (written != aicam_pack_size(&pack)) {
        /* 磁盘满与"包内容坏了"是两件事：这里读回后再判断太贵，直接按 errno 报，
         * 由调用方决定要不要滚动（B-08）。 */
        fprintf(stderr, "证据包写入不完整（%s）\n",
                (errno == ENOSPC) ? "磁盘已满，建议先滚动旧包（--pack-keep/--pack-max-mb）"
                                  : "写入中断");
        return 9;
    }
    return 0;
}

static int cmd_judge(const char *wpath, const char *tpath, const char *img_path,
                     const char *metric_s, double limit, const char *clause,
                     const char *out_pack, const aicam_roi *roi, const char *roi_txt)
{
    aicam_arena    root;
    aicam_arena    zones[4];
    aicam_filemap  wmap;
    aicam_weights  w;
    aicam_vit      v;
    aicam_metric   metric;
    aicam_status   st;
    aicam_filemap  tmap;
    aicam_weights  tw;
    aicam_tensor   tmpl;
    uint8_t       *raw = NULL;
    size_t         raw_len = 0;
    float         *pooled = NULL;
    aicam_frame_io io;
    double         dist = 0.0;
    aicam_decision dec;
    aicam_digest   dig;
    aicam_tensor   t_chw;
    aicam_tensor   t_pool;
    char           json[1024];
    char           timing[192];
    const char    *base;
    uint64_t       trace[AICAM_TRACE_MAX];   /* 逐层指纹：patch + 每层 + pooled */
    int            trace_n = 0;
    aicam_ns       t_rd0;
    aicam_ns       t_rd1;
    aicam_ns       t_jd0;
    aicam_ns       t_jd1;
    pack_req       req;

    if (strcmp(metric_s, "l2") != 0 && strcmp(metric_s, "cosine") != 0) {
        fprintf(stderr, "度量只支持 l2 / cosine，收到 %s\n", metric_s);
        return 1;
    }
    metric = (strcmp(metric_s, "cosine") == 0) ? AICAM_METRIC_COSINE : AICAM_METRIC_L2;

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    st = aicam_filemap_open(wpath, &wmap);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取权重失败: %s (%s)\n", wpath, aicam_status_str(st));
        return 3;
    }
    /* B-05：权重指纹在装配之前就算——装配失败时这个值也已经定了，
     * 而装配成功之后 mmap 的内容不再变化 */
    aicam_fp_hex(wmap.base, wmap.len, g_weight_hex);
    st = aicam_weights_load(&zones[0], wmap.base, wmap.len, &w);
    if (st == AICAM_OK) {
        st = aicam_vit_load_auto(&zones[0], &w, &v, NULL);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "权重装配失败 (%s)\n", aicam_status_str(st));
        return 4;
    }

    /* 模板：容器里一条名为 "template" 的 1 维向量，长度必须等于 d_model */
    st = aicam_filemap_open(tpath, &tmap);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取模板失败: %s (%s)\n", tpath, aicam_status_str(st));
        return 3;
    }
    st = aicam_weights_load(&zones[0], tmap.base, tmap.len, &tw);
    if (st == AICAM_OK) {
        int dim1[1];
        dim1[0] = v.d_model;
        st = aicam_weights_bind(&tw, "template", AICAM_DT_F32, 1, dim1, &tmpl);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "模板无效：需要 1 维 %d 元素、名为 template 的 f32 条目 (%s)\n",
                v.d_model, aicam_status_str(st));
        return 5;
    }

    t_rd0 = aicam_now_ns();
    st = aicam_read_file_arena(&zones[2], img_path, &raw, &raw_len);
    t_rd1 = aicam_now_ns();
    if (st != AICAM_OK) {
        fprintf(stderr, "取帧失败: %s (%s)\n", img_path, aicam_status_str(st));
        return 3;
    }
    pooled = (float *)aicam_arena_alloc(&zones[1], (size_t)v.d_model * sizeof(float), 64u);
    if (pooled == NULL) {
        fprintf(stderr, "激活区不足：需要 %d 个 float\n", v.d_model);
        return 5;
    }
    (void)memset(&io, 0, sizeof io);
    if (v.n_layers + 2 <= AICAM_TRACE_MAX) {
        aicam_vit_trace_bind(&v, trace, AICAM_TRACE_MAX);   /* 逐层指纹，供对拍定位到层 */
        trace_n = v.n_layers + 2;
    }
    st = aicam_frame_features_roi(&zones[2], &zones[1], &v, raw, raw_len, roi, pooled, &io);
    if (st != AICAM_OK) {
        fprintf(stderr, "取帧/预处理/前向失败 (%s)\n", aicam_status_str(st));
        return (st == AICAM_ERR_NOMEM) ? 5 : 7;
    }

    t_jd0 = aicam_now_ns();
    st = aicam_template_distance(metric, pooled, (const float *)tmpl.data, v.d_model, &dist);
    if (st != AICAM_OK) {
        fprintf(stderr, "距离计算失败 (%s)\n", aicam_status_str(st));
        return 7;
    }

    /* 摘要链：帧 CHW + 塔输出，两层的链值进记录 */
    t_chw.dt = AICAM_DT_F32;
    t_chw.ndim = 3;
    t_chw.dim[0] = 3;
    t_chw.dim[1] = v.h;
    t_chw.dim[2] = v.w;
    t_chw.dim[3] = 0;
    t_chw.count = io.chw_count;
    t_chw.data = (void *)io.chw;
    t_pool.dt = AICAM_DT_F32;
    t_pool.ndim = 1;
    t_pool.dim[0] = v.d_model;
    t_pool.dim[1] = 0;
    t_pool.dim[2] = 0;
    t_pool.dim[3] = 0;
    t_pool.count = (size_t)v.d_model;
    t_pool.data = pooled;

    (void)memset(&dig, 0, sizeof dig);
    st = aicam_digest_init(&zones[2], 8, &dig);
    if (st == AICAM_OK) {
        st = aicam_digest_add(&dig, "frame.chw", &t_chw);
    }
    if (st == AICAM_OK) {
        st = aicam_digest_add(&dig, "tower.pooled", &t_pool);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "摘要失败 (%s)\n", aicam_status_str(st));
        return 7;
    }

    (void)memset(&dec, 0, sizeof dec);
    base = strrchr(img_path, '/');
    base = (base != NULL) ? base + 1 : img_path;
    (void)snprintf(dec.frame_id, sizeof dec.frame_id, "%s", base);
    dec.rule.cmp = AICAM_CMP_GE;
    dec.rule.measured = dist;
    dec.rule.limit = limit;
    (void)snprintf(dec.rule.rule_id, sizeof dec.rule.rule_id, "R-template");
    (void)snprintf(dec.rule.clause, sizeof dec.rule.clause, "%s", clause);
    st = aicam_rule_apply(&dec.rule);
    /* HOLD 是合法结论（依据不足），照样出记录；只有既非 HOLD 又出错才中止 */
    if (st != AICAM_OK && dec.rule.verdict != AICAM_VERDICT_HOLD) {
        fprintf(stderr, "判定失败 (%s)\n", aicam_status_str(st));
        return 7;
    }
    if (dec.rule.verdict == AICAM_VERDICT_HOLD) {
        fprintf(stderr, "依据不足：%s，结论按 HOLD 记录（不判合格）\n", aicam_status_str(st));
    }
    dec.frame_hash = aicam_digest_bytes(io.rgb, io.rgb_count);
    dec.tensor_chain = aicam_digest_chain(&dig);
    (void)snprintf(dec.stage, sizeof dec.stage, "template.%s", aicam_metric_str(metric));
    (void)snprintf(dec.kernel, sizeof dec.kernel, "ref.scalar");
    if (roi_txt != NULL) {
        /* 全帧 ROI 等于没有 ROI：不写进记录，避免"同一帧两种身份" */
        (void)snprintf(dec.roi, sizeof dec.roi, "%s", roi_txt);
    }
    /* B-05：记录里钉住"哪一份权重" */
    (void)snprintf(dec.weight_sha256, sizeof dec.weight_sha256, "%s", g_weight_hex);

    st = aicam_emit_decision(&dec, json, sizeof json);
    if (st != AICAM_OK) {
        fprintf(stderr, "JSON 输出失败 (%s)\n", aicam_status_str(st));
        return 8;
    }
    t_jd1 = aicam_now_ns();

    printf("metric         : %s\n", aicam_metric_str(metric));
    if (roi_txt != NULL) {
        printf("roi            : %s\n", roi_txt);
    }
    printf("measured       : %.9g\n", dist);
    printf("limit          : %.9g\n", limit);
    printf("verdict        : %s\n", aicam_verdict_str(dec.rule.verdict));
    printf("chain          : %016llx\n", (unsigned long long)dec.tensor_chain);
    printf("%s\n", json);
    push_record(json);

    /* 可选：写证据包（帧 + 特征 + 逐层指纹 + 结论 + 模板/权重/环境/耗时） */
    if (out_pack != NULL) {
        format_timing(timing, sizeof timing, aicam_ns_to_ms(t_rd1 - t_rd0),
                      aicam_ns_to_ms(t_jd1 - t_jd0), &io);
        req.raw = raw;
        req.raw_len = raw_len;
        req.pooled = pooled;
        req.d_model = v.d_model;
        req.trace = trace;
        req.trace_n = trace_n;
        req.json = json;
        req.tmpl = (const float *)tmpl.data;
        req.tmpl_len = v.d_model;
        req.timing = timing;
        if (emit_pack(&zones[2], out_pack, &req) != 0) {
            return 9;
        }
    }
    (void)aicam_filemap_close(&wmap);
    (void)aicam_filemap_close(&tmap);
    if (dec.rule.verdict == AICAM_VERDICT_NG) {
        return 20;
    }
    return (dec.rule.verdict == AICAM_VERDICT_HOLD) ? 21 : 0;
}

/* B-10 复现器：拿证据包把结论重算一遍，逐项说出哪一项对不上
 * 顺序是硬性的：先 verify（manifest 钉住整包），再取条目，再重算。
 * 任何一项不一致都算复现失败——不做"六项里五项一致就算通过"这种让步。 */
/* 命令行 --roi 是"兜底区域"：规则行自己写了 roi 就以规则为准，没写才用这里的。
 * 在装载后一次性填进规则集，比在每处调用点各判一次更稳——分组、前向、记录、包名
 * 都读同一份数据，不会出现"记录里有 roi、前向却按整帧算"这种对不上。 */
static void rules_default_roi(aicam_rules *rs, const aicam_roi *g_roi)
{
    int i;

    if (g_roi == NULL) {
        return;
    }
    for (i = 0; i < rs->count; i++) {
        if (!rs->rules[i].has_roi) {
            rs->rules[i].roi = *g_roi;
            rs->rules[i].has_roi = !aicam_roi_is_full(g_roi);
        }
    }
}

/* 规则自带的 ROI：未声明或全帧都按整帧处理（返回 NULL，走"没有 ROI"的通路） */
static const aicam_roi *rule_roi(const aicam_rule *r)
{
    return (r->has_roi && !aicam_roi_is_full(&r->roi)) ? &r->roi : NULL;
}

/* 两条规则是否看同一块区域：用坐标逐值比，不用格式化文本比——
 * "0.5" 与 "0.50" 是同一块区域，文本比较会把它们当成两组，白算一遍前向。 */
static int rule_roi_same(const aicam_rule *a, const aicam_rule *b)
{
    const aicam_roi *ra = rule_roi(a);
    const aicam_roi *rb = rule_roi(b);

    if (ra == NULL || rb == NULL) {
        return (ra == NULL && rb == NULL) ? 1 : 0;
    }
    return (ra->x == rb->x && ra->y == rb->y && ra->w == rb->w && ra->h == rb->h) ? 1 : 0;
}

/* 规则集里一共有几个不同 ROI 组（沿用分组口径，坐标逐值比）。
 * 先数清楚再开跑：内存是按组累加的，等跑到第 9 组才拒会让前 8 组的结果已经写出去，
 * 那半份输出看起来像"这帧只判了这几条"，比直接报错更危险。 */
static int rule_roi_groups(const aicam_rules *rs)
{
    int seen[AICAM_RULES_MAX];
    int i;
    int j;
    int n = 0;

    (void)memset(seen, 0, sizeof seen);
    for (i = 0; i < rs->count; i++) {
        if (seen[i]) {
            continue;
        }
        n++;
        for (j = i; j < rs->count; j++) {
            if (rule_roi_same(&rs->rules[i], &rs->rules[j])) {
                seen[j] = 1;
            }
        }
    }
    return n;
}


/* 按规则集判定：权重 + 规则集 + 一帧 → 每条规则一行 JSON
 *
 * 与 --judge 的差别只在"规则从哪来"：这里从文件读，所以同一次判定能同时按多条条款出结论，
 * 而且条款号和规则编号不是调用者随手打的字符串，而是规则集里冻结的那一份。
 * stdout 只放 JSON（一行一条，键序固定），人看的摘要走 stderr——机器读的那份不该被人文排版污染。
 */
static int cmd_rules(const char *rpath, const char *wpath, const char *img_path,
                     const char *pack_dir, const aicam_roi *g_roi)
{
    aicam_arena    root;
    aicam_arena    zones[4];
    aicam_rules    rs;
    aicam_filemap  wmap;
    aicam_weights  w;
    aicam_vit      v;
    aicam_status   st;
    uint8_t       *raw = NULL;
    size_t         raw_len = 0;
    float         *pooled = NULL;
    aicam_frame_io io;
    aicam_digest   dig;
    aicam_tensor   t_chw;
    aicam_tensor   t_pool;
    aicam_decision dec;
    char           json[1024];
    const char    *base;
    int            i;
    int            j;
    int            done[AICAM_RULES_MAX];
    uint64_t       trace[AICAM_TRACE_MAX];   /* 逐层指纹：进证据包，供对拍定位到层 */
    int            trace_n = 0;
    int            n_ng = 0;
    int            n_hold = 0;
    aicam_ns       t_rd0;
    aicam_ns       t_rd1;
    aicam_ns       t_jd0;
    aicam_ns       t_jd1;
    char           timing[192];
    pack_req       req;

    /* 先读规则集：规则写错了应该在看权重之前就报出来 */
    st = aicam_rules_load(&rs, rpath);
    if (st != AICAM_OK) {
        fprintf(stderr, "规则集无效: %s (%s)\n", rpath, aicam_status_str(st));
        return 1;
    }
    rules_default_roi(&rs, g_roi);   /* 命令行 --roi 兜底：规则自己写了就仍用规则的 */
    /* 组数先数清楚再开跑：内存按组累加，跑到一半才拒会留下半份输出 */
    if (rule_roi_groups(&rs) > AICAM_ROI_GROUPS_MAX) {
        fprintf(stderr,
                "规则集里有 %d 个不同 ROI（一帧上限 %d）：请按区域拆成多份规则集，"
                "或调大 AICAM_ROI_GROUPS_MAX（内存按组累加）\n",
                rule_roi_groups(&rs), AICAM_ROI_GROUPS_MAX);
        return 1;
    }

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    st = aicam_filemap_open(wpath, &wmap);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取权重失败: %s (%s)\n", wpath, aicam_status_str(st));
        return 3;
    }
    aicam_fp_hex(wmap.base, wmap.len, g_weight_hex);   /* B-05 */
    st = aicam_weights_load(&zones[0], wmap.base, wmap.len, &w);
    if (st == AICAM_OK) {
        st = aicam_vit_load_auto(&zones[0], &w, &v, NULL);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "权重装配失败 (%s)\n", aicam_status_str(st));
        return 4;
    }
    if (v.n_layers + 2 <= AICAM_TRACE_MAX) {
        aicam_vit_trace_bind(&v, trace, AICAM_TRACE_MAX);   /* 逐层指纹进证据包 */
        trace_n = v.n_layers + 2;
    }

    t_rd0 = aicam_now_ns();
    st = aicam_read_file_arena(&zones[2], img_path, &raw, &raw_len);
    t_rd1 = aicam_now_ns();
    if (st != AICAM_OK) {
        fprintf(stderr, "取帧失败: %s (%s)\n", img_path, aicam_status_str(st));
        return 3;
    }
    pooled = (float *)aicam_arena_alloc(&zones[1], (size_t)v.d_model * sizeof(float), 64u);
    if (pooled == NULL) {
        fprintf(stderr, "激活区不足：需要 %d 个 float\n", v.d_model);
        return 5;
    }

    base = strrchr(img_path, '/');
    base = (base != NULL) ? base + 1 : img_path;

    /* 按 ROI 分组：同一块区域上的多条条款共用一次前向。
     * 不同区域各算一次——区域不同，特征与链值都不同，共用一个特征就是拿别人的量值判本条。 */
    (void)memset(done, 0, sizeof done);
    for (i = 0; i < rs.count; i++) {
        const aicam_rule *grp;
        aicam_filemap     tmap;
        aicam_weights     tw;
        aicam_tensor      tmpl;
        int               dim1[1];

        if (done[i]) {
            continue;
        }
        grp = &rs.rules[i];

        (void)memset(&io, 0, sizeof io);
        st = aicam_frame_features_roi(&zones[2], &zones[1], &v, raw, raw_len, rule_roi(grp),
                                      pooled, &io);
        if (st != AICAM_OK) {
            fprintf(stderr, "取帧/预处理/前向失败 (%s)\n", aicam_status_str(st));
            return (st == AICAM_ERR_NOMEM) ? 5 : 7;
        }

        /* 链值必须与"这一组看的那块区域"对应：换了区域，chw 与 pooled 都变，链值跟着变 */
        t_chw.dt = AICAM_DT_F32;
        t_chw.ndim = 3;
        t_chw.dim[0] = 3;
        t_chw.dim[1] = v.h;
        t_chw.dim[2] = v.w;
        t_chw.dim[3] = 0;
        t_chw.count = io.chw_count;
        t_chw.data = (void *)io.chw;
        t_pool.dt = AICAM_DT_F32;
        t_pool.ndim = 1;
        t_pool.dim[0] = v.d_model;
        t_pool.dim[1] = 0;
        t_pool.dim[2] = 0;
        t_pool.dim[3] = 0;
        t_pool.count = (size_t)v.d_model;
        t_pool.data = pooled;

        (void)memset(&dig, 0, sizeof dig);
        st = aicam_digest_init(&zones[2], 8, &dig);
        if (st == AICAM_OK) {
            st = aicam_digest_add(&dig, "frame.chw", &t_chw);
        }
        if (st == AICAM_OK) {
            st = aicam_digest_add(&dig, "tower.pooled", &t_pool);
        }
        if (st != AICAM_OK) {
            fprintf(stderr, "摘要失败 (%s)\n", aicam_status_str(st));
            return 7;
        }

        for (j = i; j < rs.count; j++) {
            const aicam_rule *r = &rs.rules[j];
            char              roi_txt[64];
            double            dist = 0.0;

            if (done[j] || !rule_roi_same(r, grp)) {
                continue;
            }
            done[j] = 1;

            st = aicam_filemap_open(r->tmpl_path, &tmap);
            if (st != AICAM_OK) {
                fprintf(stderr, "规则 %s：读取模板失败 %s (%s)\n", r->id, r->tmpl_path,
                        aicam_status_str(st));
                return 3;
            }
            st = aicam_weights_load(&zones[0], tmap.base, tmap.len, &tw);
            if (st == AICAM_OK) {
                dim1[0] = v.d_model;
                st = aicam_weights_bind(&tw, "template", AICAM_DT_F32, 1, dim1, &tmpl);
            }
            if (st != AICAM_OK) {
                (void)aicam_filemap_close(&tmap);
                fprintf(stderr, "规则 %s：模板无效，需要 1 维 %d 元素 f32 条目 (%s)\n", r->id,
                        v.d_model, aicam_status_str(st));
                return 5;
            }
            t_jd0 = aicam_now_ns();
            st = aicam_template_distance(r->metric, pooled, (const float *)tmpl.data, v.d_model,
                                         &dist);
            if (st != AICAM_OK) {
                (void)aicam_filemap_close(&tmap);
                fprintf(stderr, "规则 %s：距离计算失败 (%s)\n", r->id, aicam_status_str(st));
                return 7;
            }

            (void)memset(&dec, 0, sizeof dec);
            (void)snprintf(dec.frame_id, sizeof dec.frame_id, "%s", base);
            dec.rule.cmp = AICAM_CMP_GE;
            dec.rule.measured = dist;
            dec.rule.limit = r->threshold;
            (void)snprintf(dec.rule.rule_id, sizeof dec.rule.rule_id, "%s", r->id);
            (void)snprintf(dec.rule.clause, sizeof dec.rule.clause, "%s", r->clause);
            st = aicam_rule_apply(&dec.rule);
            if (st != AICAM_OK && dec.rule.verdict != AICAM_VERDICT_HOLD) {
                fprintf(stderr, "规则 %s：判定失败 (%s)\n", r->id, aicam_status_str(st));
                return 7;
            }
            dec.frame_hash = aicam_digest_bytes(io.rgb, io.rgb_count);
            dec.tensor_chain = aicam_digest_chain(&dig);
            (void)snprintf(dec.stage, sizeof dec.stage, "template.%s",
                           aicam_metric_str(r->metric));
            (void)snprintf(dec.kernel, sizeof dec.kernel, "ref.scalar");
            (void)snprintf(dec.weight_sha256, sizeof dec.weight_sha256, "%s", g_weight_hex);
            if (r->has_roi && aicam_roi_format(&r->roi, roi_txt, sizeof roi_txt) == AICAM_OK) {
                (void)snprintf(dec.roi, sizeof dec.roi, "%s", roi_txt);
            }

            st = aicam_emit_decision(&dec, json, sizeof json);
            if (st != AICAM_OK) {
                fprintf(stderr, "JSON 输出失败 (%s)\n", aicam_status_str(st));
                return 8;
            }
            t_jd1 = aicam_now_ns();
            printf("%s\n", json);
            push_record(json);
            fprintf(stderr, "%-16s %-6s measured=%.9g limit=%.9g  clause=%s  %s\n", r->id,
                    aicam_metric_str(r->metric), dist, r->threshold, r->clause,
                    aicam_verdict_str(dec.rule.verdict));

            /* 可选：每条条款各出一份证据包。规则模式下"一帧多结论"，包必须按条款分开——
             * 一份包含两条结论，对方拆包核验时就没法把"这条为什么 NG"单独递给第三方。 */
            if (pack_dir != NULL) {
                char fsafe[72];
                char safe[40];
                char pbuf[256];
                int  plen;

                make_pack_id(base, fsafe, sizeof fsafe);
                make_pack_id(r->id, safe, sizeof safe);
                plen = snprintf(pbuf, sizeof pbuf, "%s/%s-%s.evp", pack_dir, fsafe, safe);
                if (plen <= 0 || (size_t)plen >= sizeof pbuf) {
                    fprintf(stderr, "规则 %s：证据包路径过长（目录 %s）\n", r->id, pack_dir);
                    return 9;
                }
                format_timing(timing, sizeof timing, aicam_ns_to_ms(t_rd1 - t_rd0),
                              aicam_ns_to_ms(t_jd1 - t_jd0), &io);
                req.raw = raw;
                req.raw_len = raw_len;
                req.pooled = pooled;
                req.d_model = v.d_model;
                req.trace = trace;
                req.trace_n = trace_n;
                req.json = json;
                req.tmpl = (const float *)tmpl.data;
                req.tmpl_len = v.d_model;
                req.timing = timing;
                if (emit_pack(&zones[2], pbuf, &req) != 0) {
                    fprintf(stderr, "规则 %s：证据包未写成（%s）\n", r->id, pbuf);
                    return 9;
                }
                fprintf(stderr, "pack           : %s\n", pbuf);
            }
            /* 模板摘要要读 mmap 里的字节，所以关图必须在出包之后：
             * 先关再读是从已解除映射的地址上取数（实测就是段错误）。 */
            (void)aicam_filemap_close(&tmap);
            if (dec.rule.verdict == AICAM_VERDICT_NG) {
                n_ng++;
            } else if (dec.rule.verdict == AICAM_VERDICT_HOLD) {
                n_hold++;
            }
        }
    }

    fprintf(stderr, "rules          : %d 条（%s），NG %d，HOLD %d\n", rs.count,
            (rs.standard[0] != '\0') ? rs.standard : "未声明标准", n_ng, n_hold);
    (void)aicam_filemap_close(&wmap);

    if (n_ng > 0) {
        return 20;
    }
    return (n_hold > 0) ? 21 : 0;
}

/* 批次判定：一份规则集 + 一个清单 → 每帧每规则一行 JSON + 实测耗时分布（A-12 宿主侧）
 *
 * 这里唯一新增的东西是"重复"：同一份权重、同一份规则、同一段代码，跑 N 帧。
 * 每帧的临时区在**同一块静态内存上重建**（地址不变，确定性不受影响），不累计也不释放；
 * 计时只发生在宿主层，判定记录里不写时间戳——时间戳该由客户的采集系统打，
 * 我们写进去只会让同一帧两次复核得到两份不同的记录。
 */
/* rounds > 1 即"浸泡"模式（A-12 第三条门禁：连续运行内存不增长）。
 *
 * 为什么不写脚本反复调 --batch：那样每轮都是新进程，内存只会回到开跑前的基线，
 * 永远测不出进程内累积的泄漏。所以浸泡必须在**同一个进程**里重复整批，
 * 原地复用的是同一块静态帧区与同一份权重映射。
 *
 * 浸泡模式不写 JSONL 也不出包：重复轮次会把同一帧写出多份记录，
 * 拿去做报告会把覆盖率算重（看起来"多判了几十帧"）。 */
static int cmd_batch(const char *rpath, const char *wpath, const char *manifest,
                     const char *out_path, const char *pack_dir, int rounds,
                     const aicam_roi *g_roi)
{
    aicam_arena     root;
    aicam_arena     zones[4];
    aicam_arena     frame_zone;
    aicam_rules     rs;
    aicam_batch     batch;
    aicam_filemap   wmap;
    aicam_weights   w;
    aicam_vit       v;
    aicam_status    st;
    float          *pooled = NULL;
    float          *tmpl_buf = NULL;
    double         *ms = NULL;
    int             n_rule_ng[AICAM_RULES_MAX];
    int             n_rule_hold[AICAM_RULES_MAX];
    int             n_frame_ng = 0;
    int             n_frame_hold = 0;
    FILE           *out = NULL;
    int             i;
    int             k;
    int             j;
    int             done[AICAM_RULES_MAX];
    uint64_t        trace[AICAM_TRACE_MAX];   /* 逐层指纹：NG 证据包用 */
    int             trace_n = 0;
    int             n_pack = 0;
    double          p50 = 0.0;
    double          p95 = 0.0;
    double          total_ms = 0.0;
    aicam_ns        t_all0;
    aicam_ns        t_all1;
    int             round;
    long            rss_base = -1;
    long            rss_max = -1;
    long            rss_now = -1;
    long            rss_growth = 0;
    aicam_pack_policy pol;
    int             n_rotated = 0;
    double          sum_ingest = 0.0;
    double          sum_decode = 0.0;
    double          sum_prep = 0.0;
    double          sum_forward = 0.0;
    double          sum_judge = 0.0;
    long            n_frames_done = 0;
    long            n_skipped = 0;     /* D-04：坏帧跳过数（不阻塞后续帧） */
    char            timing[192];
    pack_req        req;

    pol.keep_max = g_pack_keep;
    pol.max_bytes = (long long)g_pack_max_mb * 1024LL * 1024LL;

    if (rounds > 1) {
        /* 浸泡：不落盘，避免同一帧被写进记录多次 */
        out_path = NULL;
        pack_dir = NULL;
    }

    /* 包目录：清单里给的是"写到哪里"，不该要求调用方先建好。
     * 不存在就建一层（与 aicam-serve.sh 的行为一致）；建不出来就现在报清楚，
     * 而不是等到第一条 NG 才以"容量不足"的样子失败。 */
    if (pack_dir != NULL && *pack_dir != '\0') {
        if (mkdir(pack_dir, 0755) != 0 && errno != EEXIST) {
            fprintf(stderr, "包目录不可用: %s (%s)\n", pack_dir, strerror(errno));
            return 9;
        }
    }

    st = aicam_rules_load(&rs, rpath);
    if (st != AICAM_OK) {
        fprintf(stderr, "规则集无效: %s (%s)\n", rpath, aicam_status_str(st));
        return 1;
    }
    rules_default_roi(&rs, g_roi);   /* 命令行 --roi 兜底：规则自己写了就仍用规则的 */
    /* 一帧上不同 ROI 的组数有上限：内存按组累加，而且超了会在第 N 帧才炸 */
    if (rule_roi_groups(&rs) > AICAM_ROI_GROUPS_MAX) {
        fprintf(stderr, "规则集里有 %d 个不同 ROI（一帧上限 %d），请拆分规则集\n",
                rule_roi_groups(&rs), AICAM_ROI_GROUPS_MAX);
        return 1;
    }

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    st = aicam_batch_load(&zones[3], &batch, manifest);
    if (st != AICAM_OK) {
        fprintf(stderr, "批次清单无效: %s (%s)\n", manifest, aicam_status_str(st));
        return 1;
    }

    st = aicam_filemap_open(wpath, &wmap);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取权重失败: %s (%s)\n", wpath, aicam_status_str(st));
        return 3;
    }
    aicam_fp_hex(wmap.base, wmap.len, g_weight_hex);   /* B-05：整批共用一份权重 */
    st = aicam_weights_load(&zones[0], wmap.base, wmap.len, &w);
    if (st == AICAM_OK) {
        st = aicam_vit_load_auto(&zones[0], &w, &v, NULL);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "权重装配失败 (%s)\n", aicam_status_str(st));
        return 4;
    }
    if (v.n_layers + 2 <= AICAM_TRACE_MAX) {
        aicam_vit_trace_bind(&v, trace, AICAM_TRACE_MAX);   /* 逐层指纹：NG 证据包用 */
        trace_n = v.n_layers + 2;
    }

    /* 模板一次性全部载入并复制成连续 f32：1000 帧不该把 16 个模板 mmap/munmap 一万六千次 */
    tmpl_buf = (float *)aicam_arena_alloc(
        &zones[0], (size_t)rs.count * (size_t)v.d_model * sizeof(float), 64u);
    if (tmpl_buf == NULL) {
        fprintf(stderr, "权重区不足：装不下 %d 份模板\n", rs.count);
        return 5;
    }
    for (i = 0; i < rs.count; i++) {
        aicam_filemap tmap;
        aicam_weights tw;
        aicam_tensor  tmpl;
        int           dim1[1];

        st = aicam_filemap_open(rs.rules[i].tmpl_path, &tmap);
        if (st != AICAM_OK) {
            fprintf(stderr, "规则 %s：读取模板失败 %s (%s)\n", rs.rules[i].id,
                    rs.rules[i].tmpl_path, aicam_status_str(st));
            return 3;
        }
        st = aicam_weights_load(&zones[0], tmap.base, tmap.len, &tw);
        if (st == AICAM_OK) {
            dim1[0] = v.d_model;
            st = aicam_weights_bind(&tw, "template", AICAM_DT_F32, 1, dim1, &tmpl);
        }
        if (st != AICAM_OK) {
            (void)aicam_filemap_close(&tmap);
            fprintf(stderr, "规则 %s：模板无效 (%s)\n", rs.rules[i].id, aicam_status_str(st));
            return 5;
        }
        (void)memcpy(tmpl_buf + (size_t)i * (size_t)v.d_model, tmpl.data,
                     (size_t)v.d_model * sizeof(float));
        (void)aicam_filemap_close(&tmap);
    }

    pooled = (float *)aicam_arena_alloc(&zones[1], (size_t)v.d_model * sizeof(float), 64u);
    ms = (double *)aicam_arena_alloc(&zones[3], (size_t)batch.count * sizeof(double), 8u);
    if (pooled == NULL || ms == NULL) {
        fprintf(stderr, "竞技场不足：激活区或证据区切不出来\n");
        return 5;
    }
    (void)memset(n_rule_ng, 0, sizeof n_rule_ng);
    (void)memset(n_rule_hold, 0, sizeof n_rule_hold);

    /* 每帧的临时区：固定在同一块内存上重建，地址不变 */
    if (aicam_arena_init(&frame_zone, zones[2].base, zones[2].size) != AICAM_OK) {
        fprintf(stderr, "帧区初始化失败\n");
        return 2;
    }

    if (out_path != NULL) {
        out = fopen(out_path, "wb");
        if (out == NULL) {
            fprintf(stderr, "无法写入结果文件: %s\n", out_path);
            return 3;
        }
    }

    t_all0 = aicam_now_ns();
    for (round = 0; round < rounds; round++) {
        for (i = 0; i < batch.count; i++) {
            const char    *path = batch.items[i].path;
            const char    *base;
            const aicam_roi *froi;
            uint8_t       *raw = NULL;
            size_t         raw_len = 0;
            aicam_frame_io io;
            aicam_digest   dig;
            aicam_tensor   t_chw;
            aicam_tensor   t_pool;
            aicam_ns       t0;
            aicam_ns       t1;
            aicam_ns       t_rd0;
            aicam_ns       t_rd1;
            aicam_ns       t_jd0;
            aicam_ns       t_jd1;
            double         frame_judge_ms = 0.0;
            double         frame_dec_ms = 0.0;
            double         frame_prep_ms = 0.0;
            double         frame_fwd_ms = 0.0;
            uint64_t       frame_hash;
            uint64_t       chain;

            (void)aicam_arena_init(&frame_zone, zones[2].base, zones[2].size);
            (void)memset(&io, 0, sizeof io);
            t0 = aicam_now_ns();
            t_rd0 = t0;

            st = aicam_read_file_arena(&frame_zone, path, &raw, &raw_len);
            t_rd1 = aicam_now_ns();
            if (st != AICAM_OK) {
                fprintf(stderr, "第 %d 帧取帧失败: %s (%s)\n", i + 1, path, aicam_status_str(st));
                if (g_skip_bad) {
                    fprintf(stderr, "skip frame=%s reason=%s\n", path, aicam_status_str(st));
                    n_skipped++;
                    goto frame_skipped;
                }
                if (out != NULL) {
                    (void)fclose(out);
                }
                return 3;
            }
            base = strrchr(path, '/');
            base = (base != NULL) ? base + 1 : path;

            /* 候选行（A-07 前置）：清单给了 roi 就按它判，规则自带的 roi 让位。
             * 同一帧的多个候选各占一条清单行，frame_id 靠 id 后缀区分。 */
            froi = batch.items[i].has_roi ? &batch.items[i].roi : NULL;

            /* 与 --rules 同一口径：按 ROI 分组，同一块区域上的条款共用一次前向与同一条链值。
             * 每组的中间结果都落在本帧的临时区里（同一块静态内存，地址不变）。 */
            (void)memset(done, 0, sizeof done);
            for (k = 0; k < rs.count; k++) {
                const aicam_rule *grp;
                char              json[1024];

                if (done[k]) {
                    continue;
                }
                grp = &rs.rules[k];


                st = aicam_frame_features_roi(&frame_zone, &zones[1], &v, raw, raw_len,
                                              (froi != NULL) ? froi : rule_roi(grp),
                                              pooled, &io);
                if (st != AICAM_OK) {
                    fprintf(stderr, "第 %d 帧前向失败: %s (%s)\n", i + 1, path,
                            aicam_status_str(st));
                    /* 内存不足不跳过：换个坏帧解决不了内存不够，跳过只会把问题藏起来 */
                    if (g_skip_bad && st != AICAM_ERR_NOMEM) {
                        fprintf(stderr, "skip frame=%s reason=%s\n", path, aicam_status_str(st));
                        n_skipped++;
                        goto frame_skipped;
                    }
                    if (out != NULL) {
                        (void)fclose(out);
                    }
                    return (st == AICAM_ERR_NOMEM) ? 5 : 7;
                }
                /* 一帧可能有多个 ROI 组：各组的解码/预处理/前向都算这一帧的成本 */
                frame_dec_ms += io.ms_decode;
                frame_prep_ms += io.ms_prep;
                frame_fwd_ms += io.ms_forward;

                t_chw.dt = AICAM_DT_F32;
                t_chw.ndim = 3;
                t_chw.dim[0] = 3;
                t_chw.dim[1] = v.h;
                t_chw.dim[2] = v.w;
                t_chw.dim[3] = 0;
                t_chw.count = io.chw_count;
                t_chw.data = (void *)io.chw;
                t_pool.dt = AICAM_DT_F32;
                t_pool.ndim = 1;
                t_pool.dim[0] = v.d_model;
                t_pool.dim[1] = 0;
                t_pool.dim[2] = 0;
                t_pool.dim[3] = 0;
                t_pool.count = (size_t)v.d_model;
                t_pool.data = pooled;

                (void)memset(&dig, 0, sizeof dig);
                st = aicam_digest_init(&frame_zone, 8, &dig);
                if (st == AICAM_OK) {
                    st = aicam_digest_add(&dig, "frame.chw", &t_chw);
                }
                if (st == AICAM_OK) {
                    st = aicam_digest_add(&dig, "tower.pooled", &t_pool);
                }
                if (st != AICAM_OK) {
                    fprintf(stderr, "第 %d 帧摘要失败 (%s)\n", i + 1, aicam_status_str(st));
                    if (out != NULL) {
                        (void)fclose(out);
                    }
                    return 7;
                }
                frame_hash = aicam_digest_bytes(io.rgb, io.rgb_count);
                chain = aicam_digest_chain(&dig);

                for (j = k; j < rs.count; j++) {
                    const aicam_rule *r = &rs.rules[j];
                    aicam_decision    dec;
                    char              roi_txt[64];
                    double            dist = 0.0;

                    if (done[j] || (froi == NULL && !rule_roi_same(r, grp))) {
                        continue;
                    }
                    done[j] = 1;

                    t_jd0 = aicam_now_ns();
                    st = aicam_template_distance(r->metric, pooled,
                                                 tmpl_buf + (size_t)j * (size_t)v.d_model, v.d_model,
                                                 &dist);
                    if (st != AICAM_OK) {
                        fprintf(stderr, "第 %d 帧规则 %s 距离失败 (%s)\n", i + 1, r->id,
                                aicam_status_str(st));
                        if (g_skip_bad) {
                            fprintf(stderr, "skip frame=%s reason=%s\n", path,
                                    aicam_status_str(st));
                            n_skipped++;
                            goto frame_skipped;
                        }
                        if (out != NULL) {
                            (void)fclose(out);
                        }
                        return 7;
                    }
                    (void)memset(&dec, 0, sizeof dec);
                    /* frame_id 是定长 64 的字段。超长文件名不截断——截断会让两帧同名，
                     * 记录里的帧标识一旦重名，复核就对不上是哪一张了 */
                    if (batch.items[i].label[0] != '\0') {
                        size_t blen = strlen(base);
                        size_t llen = strlen(batch.items[i].label);
                        if (blen + 1u + llen >= sizeof dec.frame_id) {
                            fprintf(stderr,
                                    "第 %d 帧候选标识过长（帧名+id 上限 %zu 字符）: %s#%s\n",
                                    i + 1, sizeof dec.frame_id - 1u, base,
                                    batch.items[i].label);
                            if (out != NULL) {
                                (void)fclose(out);
                            }
                            return 8;
                        }
                        /* 用逐段拷贝而不是 snprintf：长度已判过，gcc 仍会为 "%s#%s" 报
                         * 截断警告，而我们的纪律是 0 警告——这里不该靠改标志位压下去 */
                        (void)memcpy(dec.frame_id, base, blen);
                        dec.frame_id[blen] = '#';
                        (void)memcpy(dec.frame_id + blen + 1u, batch.items[i].label, llen + 1u);
                    } else if (strlen(base) >= sizeof dec.frame_id) {
                        fprintf(stderr,
                                "第 %d 帧文件名过长（上限 %zu 字符），无法写入判定记录: %s\n", i + 1,
                                sizeof dec.frame_id - 1u, path);
                        if (out != NULL) {
                            (void)fclose(out);
                        }
                        return 8;
                    } else {
                        (void)memcpy(dec.frame_id, base, strlen(base) + 1u);
                    }
                    dec.rule.cmp = AICAM_CMP_GE;
                    dec.rule.measured = dist;
                    dec.rule.limit = r->threshold;
                    (void)snprintf(dec.rule.rule_id, sizeof dec.rule.rule_id, "%s", r->id);
                    (void)snprintf(dec.rule.clause, sizeof dec.rule.clause, "%s", r->clause);
                    st = aicam_rule_apply(&dec.rule);
                    if (st != AICAM_OK && dec.rule.verdict != AICAM_VERDICT_HOLD) {
                        fprintf(stderr, "第 %d 帧规则 %s 判定失败 (%s)\n", i + 1, r->id,
                                aicam_status_str(st));
                        if (out != NULL) {
                            (void)fclose(out);
                        }
                        return 7;
                    }
                    dec.frame_hash = frame_hash;
                    dec.tensor_chain = chain;
                    (void)snprintf(dec.stage, sizeof dec.stage, "template.%s",
                                   aicam_metric_str(r->metric));
                    (void)snprintf(dec.kernel, sizeof dec.kernel, "ref.scalar");
                    (void)snprintf(dec.weight_sha256, sizeof dec.weight_sha256, "%s",
                                   g_weight_hex);   /* B-05 */
                    if (froi != NULL) {
                        if (aicam_roi_format(froi, roi_txt, sizeof roi_txt) == AICAM_OK) {
                            (void)snprintf(dec.roi, sizeof dec.roi, "%s", roi_txt);
                        }
                    } else if (r->has_roi
                        && aicam_roi_format(&r->roi, roi_txt, sizeof roi_txt) == AICAM_OK) {
                        (void)snprintf(dec.roi, sizeof dec.roi, "%s", roi_txt);
                    }

                    st = aicam_emit_decision(&dec, json, sizeof json);
                    if (st != AICAM_OK) {
                        fprintf(stderr, "第 %d 帧 JSON 输出失败 (%s)\n", i + 1, aicam_status_str(st));
                        if (out != NULL) {
                            (void)fclose(out);
                        }
                        return 8;
                    }
                    t_jd1 = aicam_now_ns();
                    frame_judge_ms += aicam_ns_to_ms(t_jd1 - t_jd0);
                    if (out != NULL) {
                        (void)fprintf(out, "%s\n", json);
                    } else if (rounds == 1) {
                        /* 浸泡模式不逐条打印：几万帧次的记录刷满终端读不过来，
                         * 也容易被当成"这次复核的记录"被抄走 */
                        printf("%s\n", json);
                    }
                    /* 投递按"帧×条款"逐条发：接收端要的就是这个粒度；
                     * 浸泡模式（rounds>1）不投——重复投递会被对方当成重复记录。 */
                    if (rounds == 1) {
                        push_record(json);
                    }
                    if (dec.rule.verdict == AICAM_VERDICT_NG) {
                        n_rule_ng[j]++;
                        /* 只对 NG 出包，不是偷懒：1000 帧 × 16 条款全出包是几万个文件，
                         * 审计真正要递交的恰恰是"有分歧的那几条"。要全量加 --pack-all 再议。 */
                        if (pack_dir != NULL) {
                            char fsafe[72];
                            char safe[40];
                            char pbuf[256];
                            int  plen;

                            /* 包名用"帧名-规则编号"，不用帧序号：报告要按 frame_id + 规则找包，
                             * 序号得回头查清单才知道是第几帧，换个批就指错。
                             * 候选行还要带 id，否则同一帧的两个候选会写同名包、后者覆盖前者。 */
                            if (batch.items[i].label[0] != '\0') {
                                char joined[96];
                                (void)snprintf(joined, sizeof joined, "%s#%s", base,
                                               batch.items[i].label);
                                make_pack_id(joined, fsafe, sizeof fsafe);
                            } else {
                                make_pack_id(base, fsafe, sizeof fsafe);
                            }
                            make_pack_id(r->id, safe, sizeof safe);
                            plen = snprintf(pbuf, sizeof pbuf, "%s/%s-%s.evp", pack_dir, fsafe, safe);
                            if (plen <= 0 || (size_t)plen >= sizeof pbuf) {
                                fprintf(stderr, "第 %d 帧规则 %s：证据包路径过长（目录 %s）\n",
                                        i + 1, r->id, pack_dir);
                                if (out != NULL) {
                                    (void)fclose(out);
                                }
                                return 9;
                            }
                            /* B-08：滚动策略开了就先按上限删旧包，再写这一份。
                             * 每写一份检查一次：目录是唯一的真相，不维护内存计数器——
                             * 中途被人工删过包时，计数器会说谎。 */
                            if (pol.keep_max > 0 || pol.max_bytes > 0) {
                                int rm = 0;
                                if (aicam_pack_make_room(pack_dir, &pol, 1, &rm) != AICAM_OK) {
                                    fprintf(stderr,
                                            "第 %d 帧规则 %s：滚动旧包失败（目录 %s），"
                                            "为不误删客户文件，本帧不出包\n",
                                            i + 1, r->id, pack_dir);
                                    if (out != NULL) {
                                        (void)fclose(out);
                                    }
                                    return 9;
                                }
                                n_rotated += rm;
                            }
                            format_timing(timing, sizeof timing,
                                          aicam_ns_to_ms(t_rd1 - t_rd0),
                                          aicam_ns_to_ms(t_jd1 - t_jd0), &io);
                            req.raw = raw;
                            req.raw_len = raw_len;
                            req.pooled = pooled;
                            req.d_model = v.d_model;
                            req.trace = trace;
                            req.trace_n = trace_n;
                            req.json = json;
                            req.tmpl = tmpl_buf + (size_t)j * (size_t)v.d_model;
                            req.tmpl_len = v.d_model;
                            req.timing = timing;
                            if (emit_pack(&frame_zone, pbuf, &req) != 0) {
                                /* 磁盘满时先滚动再试一次——只试一次：第二次还写不进去，
                                 * 说明上限给得比单份包还小，继续重试只会死循环 */
                                int rm = 0;
                                int ok_after = 0;

                                if ((pol.keep_max > 0 || pol.max_bytes > 0)
                                    && aicam_pack_rotate(pack_dir, &pol, &rm) == AICAM_OK) {
                                    n_rotated += rm;
                                    ok_after = (emit_pack(&frame_zone, pbuf, &req) == 0);
                                }
                                if (!ok_after) {
                                    fprintf(stderr,
                                            "第 %d 帧规则 %s：证据包未写成（%s）——本帧临时区装不下"
                                            "「原帧 + 解出的 RGB + 包体」（已出 %d 份），请拆小批或降分辨率\n",
                                            i + 1, r->id, pbuf, n_pack);
                                    if (out != NULL) {
                                        (void)fclose(out);
                                    }
                                    return 9;
                                }
                            }
                            n_pack++;
                        }
                    } else if (dec.rule.verdict == AICAM_VERDICT_HOLD) {
                        n_rule_hold[j]++;
                    }
                }
            }

            /* 帧级结论不另外算：任一规则 NG 即整体 NG，聚合口径与 --rules 一致 */

            t1 = aicam_now_ns();
            ms[i] = aicam_ns_to_ms(t1 - t0);
            total_ms += ms[i];
            /* B-07：五段累计。rounds>1 时取各轮均值，只用总帧次做分母 */
            sum_ingest += aicam_ns_to_ms(t_rd1 - t_rd0);
            sum_decode += frame_dec_ms;
            sum_prep += frame_prep_ms;
            sum_forward += frame_fwd_ms;
            sum_judge += frame_judge_ms;
            n_frames_done++;
        frame_skipped:
            ;   /* D-04：坏帧从这里接回，后续帧继续跑 */
        }
        /* 每一轮结束取一次驻留集：第一轮当基线（此时映射、竞技场、模板都已就位），
         * 后续只关心"比第一轮高了多少"。 -1 与 0 要分开：读不到就不出结论。 */
        rss_now = aicam_rss_kb();
        if (rss_now > 0) {
            if (round == 0) {
                rss_base = rss_now;
            }
            if (rss_now > rss_max) {
                rss_max = rss_now;
            }
        }
    }
    t_all1 = aicam_now_ns();

    if (out != NULL) {
        (void)fclose(out);
    }
    (void)aicam_batch_percentiles(ms, batch.count, &p50, &p95);
    (void)aicam_filemap_close(&wmap);

    fprintf(stderr, "frames         : %d（清单 %s）\n", batch.count, manifest);
    if (n_skipped > 0) {
        fprintf(stderr, "skipped        : %ld 帧（--skip-bad：坏帧跳过、不出结论，后续帧照常）\n",
                n_skipped);
    }
    if (rounds > 1) {
        fprintf(stderr, "rounds         : %d 轮 × %d 帧 = %d 帧次（浸泡，不落盘）\n", rounds,
                batch.count, rounds * batch.count);
    }
    fprintf(stderr, "wall           : %.1f ms（含取帧/前向/%d 条规则/JSON）\n",
            aicam_ns_to_ms(t_all1 - t_all0), rs.count);
    fprintf(stderr, "per-frame      : mean %.3f ms, P50 %.3f ms, P95 %.3f ms（末轮）\n",
            total_ms / (double)(batch.count * rounds), p50, p95);
    fprintf(stderr, "scale          : 按 P50 折算 1000 帧 ≈ %.2f s（单实例、同帧型）\n",
            /* P50 单位是 ms：1000 帧 = p50 × 1000 ms = p50 秒 */
            p50);
    for (k = 0; k < rs.count; k++) {
        fprintf(stderr, "rule %-16s clause=%-8s NG %d / %d\n", rs.rules[k].id, rs.rules[k].clause,
                n_rule_ng[k], batch.count * rounds);
        if (n_rule_ng[k] > 0) {
            n_frame_ng = 1;
        }
        if (n_rule_hold[k] > 0) {
            n_frame_hold = 1;
        }
    }
    /* B-07：五段耗时。写成一行便于回归脚本按固定位置取数；
     * 与 per-frame 的合计对不上是正常的——per-frame 含每帧的 arena 重置与文件关闭。 */
    if (n_frames_done > 0) {
        double d = (double)n_frames_done;
        fprintf(stderr,
                "stage          : ingest %.3f / decode %.3f / prep %.3f / forward %.3f / "
                "judge %.3f ms（每帧均值）\n",
                sum_ingest / d, sum_decode / d, sum_prep / d, sum_forward / d, sum_judge / d);
    }
    if (pack_dir != NULL) {
        fprintf(stderr, "packs          : %d 份（仅 NG 条款，目录 %s）\n", n_pack, pack_dir);
        if (n_rotated > 0) {
            fprintf(stderr, "packs_rotated  : %d 份旧包已按上限删除（--pack-keep %d / --pack-max-mb %d）\n",
                    n_rotated, g_pack_keep, g_pack_max_mb);
        }
    }
    if (rounds > 1) {
        /* 门禁口径：第一轮之后只允许阈值内的抖动。读不到读数时**不放行**——
         * 一个"测不出"的浸泡等于没测，不能给绿色。 */
        if (rss_base <= 0 || rss_max <= 0) {
            fprintf(stderr, "rss            : 读不到驻留集（/proc/self/statm 不可用），"
                            "本条门禁不通过\n");
            return 1;
        }
        rss_growth = rss_max - rss_base;
        fprintf(stderr, "rss            : 基线 %ld KB, 峰值 %ld KB, 增量 %ld KB（上限 %d KB）\n",
                rss_base, rss_max, rss_growth, AICAM_SOAK_GROWTH_KB);
        if (rss_growth > AICAM_SOAK_GROWTH_KB) {
            fprintf(stderr, "rss            : 超限——连续运行内存仍在增长，A-12 第三条门禁不通过\n");
            return 1;
        }
        fprintf(stderr, "rss            : 未超限（%d 轮内峰值与基线差在阈值内）\n", rounds);
    }
    if (n_frame_ng > 0) {
        return 20;
    }
    if (n_frames_done == 0 && n_skipped > 0) {
        /* 全跳过 = 这一批什么都没判出来。不能报“成功”：报告上 0 条记录配 rc=0
         * 会被读成“这批没有 NG”，是最坏的一种误解。 */
        fprintf(stderr, "全部 %ld 帧都被跳过，本批没有产生任何结论\n", n_skipped);
        return 7;
    }
    return (n_frame_hold > 0) ? 21 : 0;
}

/* 复现器：只凭证据包重跑，逐项报告差异（B-10）
 *
 * 可选的 frame_path 只为一件事：轻包里没有原帧，而审计手上通常有那帧的归档件。
 * 给了帧就按 frame.sha256 先核对"是不是同一帧"，不符立即拒——拿错一帧重算出来的
 * "不一致"会把审计引到错的地方。 */
static int cmd_replay(const char *pack_path, const char *wpath, const char *tpath,
                      const char *frame_path)
{
    aicam_arena      root;
    aicam_arena      zones[4];
    uint8_t         *pbuf = NULL;
    size_t           plen = 0;
    int              entries = 0;
    int              bad = -1;
    uint8_t          manifest[32];
    aicam_status     st;
    const uint8_t   *jpg = NULL;
    size_t           jpg_n = 0;
    const uint8_t   *js = NULL;
    size_t           js_n = 0;
    const uint8_t   *ft = NULL;
    size_t           ft_n = 0;
    const uint8_t   *ts = NULL;
    size_t           ts_n = 0;
    aicam_record     rec;
    aicam_filemap    wmap;
    aicam_weights    w;
    aicam_vit        v;
    aicam_filemap    tmap;
    aicam_weights    tw;
    aicam_tensor     tmpl;
    float           *pooled = NULL;
    aicam_frame_io   io;
    aicam_metric     metric;
    double           dist = 0.0;
    aicam_rule_result rule;
    uint8_t          tmpl_sha[32];
    char             tmpl_hex[80];
    double           max_diff = 0.0;
    int              n_diff = 0;
    aicam_replay_report rep;
    char             detail[48];
    char             now_hash[24];
    char             now_chain[24];
    int              i;

    if (prep_zones(&root, zones) != 0) {
        return 2;
    }
    st = aicam_read_file_arena(&zones[3], pack_path, &pbuf, &plen);
    if (st != AICAM_OK) {
        fprintf(stderr, "读取证据包失败: %s (%s)\n", pack_path, aicam_status_str(st));
        return 3;
    }
    st = aicam_pack_verify(pbuf, plen, &entries, manifest, &bad);
    if (st != AICAM_OK) {
        fprintf(stderr, "证据包结构不通过：%s（首个坏条目下标 %d）\n", aicam_status_str(st), bad);
        return 30;   /* 包本身坏了，谈不上复现 */
    }
    aicam_replay_reset(&rep);
    (void)snprintf(detail, sizeof detail, "%d 条, manifest 一致", entries);
    (void)aicam_replay_note(&rep, "pack.verify", 1, detail);

    if (aicam_pack_get(pbuf, plen, "frame.jpg", &jpg, &jpg_n) != AICAM_OK) {
        /* 轻包（--pack-light）只存帧摘要：完整性可核、前向不可重跑。
         * 若调用方另外给了原帧，就按摘要核对后重算——这正是审计现场的常见情形：
         * 归档里有帧，包里只有摘要。 */
        const uint8_t *fh = NULL;
        size_t         fh_n = 0;

        if (aicam_pack_get(pbuf, plen, "frame.sha256", &fh, &fh_n) != AICAM_OK) {
            fprintf(stderr, "证据包缺条目：需要 frame.jpg 或 frame.sha256\n");
            return 30;
        }
        if (frame_path == NULL) {
            fprintf(stderr,
                    "该证据包是轻包（只存 frame.sha256，未存原帧）：可校验完整性，"
                    "但不能重跑前向。要复现前向请给出原帧：--replay <包> <权重> <模板> <帧>；"
                    "或改用不带 --pack-light 出的包。\n");
            return 32;
        }
        {
            uint8_t  dig[32];
            uint8_t *fbuf = NULL;
            size_t   fbuf_n = 0u;
            int      bad_hex = 0;

            if (fh_n < 64u) {
                fprintf(stderr, "包内 frame.sha256 长度不足（%zu），拒绝据此重算\n", fh_n);
                return 30;
            }
            st = aicam_read_file_arena(&zones[3], frame_path, &fbuf, &fbuf_n);
            if (st != AICAM_OK) {
                fprintf(stderr, "读取原帧失败: %s (%s)\n", frame_path, aicam_status_str(st));
                return 3;
            }
            aicam_sha256((const void *)fbuf, fbuf_n, dig);
            for (i = 0; i < 32; i++) {
                char hex[3];
                (void)snprintf(hex, sizeof hex, "%02x", dig[i]);
                if (fh[(size_t)i * 2u] != (uint8_t)hex[0]
                    || fh[(size_t)i * 2u + 1u] != (uint8_t)hex[1]) {
                    bad_hex = 1;
                    break;
                }
            }
            if (bad_hex) {
                fprintf(stderr,
                        "原帧与包内摘要不符：%s 不是这条记录判过的那一帧，"
                        "拒绝重算（拿错帧得出的「不一致」会把审计引偏）\n", frame_path);
                return 33;
            }
            fprintf(stderr, "原帧通过帧摘要核对：%s\n", frame_path);
            jpg = fbuf;
            jpg_n = fbuf_n;
        }
    }
    if (aicam_pack_get(pbuf, plen, "decision.json", &js, &js_n) != AICAM_OK
        || aicam_pack_get(pbuf, plen, "features.txt", &ft, &ft_n) != AICAM_OK
        || aicam_pack_get(pbuf, plen, "template.sha256", &ts, &ts_n) != AICAM_OK) {
        fprintf(stderr, "证据包缺条目：需要 decision.json / features.txt / template.sha256\n");
        return 30;
    }
    st = aicam_record_parse((const char *)js, &rec);
    if (st != AICAM_OK) {
        fprintf(stderr, "判定记录不可解析 (%s)\n", aicam_status_str(st));
        return 30;
    }

    /* 权重与模板 */
    st = aicam_filemap_open(wpath, &wmap);
    if (st == AICAM_OK) {
        aicam_fp_hex(wmap.base, wmap.len, g_weight_hex);   /* B-05：先记下手上这份权重 */
        st = aicam_weights_load(&zones[0], wmap.base, wmap.len, &w);
    }
    if (st == AICAM_OK) {
        st = aicam_vit_load_auto(&zones[0], &w, &v, NULL);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "权重装配失败 (%s)\n", aicam_status_str(st));
        return 4;
    }
    st = aicam_filemap_open(tpath, &tmap);
    if (st == AICAM_OK) {
        st = aicam_weights_load(&zones[0], tmap.base, tmap.len, &tw);
    }
    if (st == AICAM_OK) {
        int dim1[1];
        dim1[0] = v.d_model;
        st = aicam_weights_bind(&tw, "template", AICAM_DT_F32, 1, dim1, &tmpl);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "模板无效 (%s)\n", aicam_status_str(st));
        return 5;
    }

    /* 重算：与出结论时同一条 pipeline、同一份权重、同一份模板 */
    pooled = (float *)aicam_arena_alloc(&zones[1], (size_t)v.d_model * sizeof(float), 64u);
    if (pooled == NULL) {
        return 5;
    }
    (void)memset(&io, 0, sizeof io);
    /* 复现必须按"当时判的那块区域"重算：候选框逐框判定后，记录里带了 roi，
     * 复现若不裁同样的区域，特征必然对不上（表现为 features 首处差异）。
     * 老包没有 roi 字段，走整帧通路——与出结论时的全帧等价性一致。 */
    if (rec.roi[0] != '\0') {
        aicam_roi r;
        st = aicam_roi_parse(rec.roi, &r);
        if (st != AICAM_OK) {
            fprintf(stderr, "记录里的 ROI 不可解析：%s\n", rec.roi);
            return 30;
        }
        st = aicam_frame_features_roi(&zones[2], &zones[1], &v, jpg, jpg_n, &r, pooled, &io);
    } else {
        st = aicam_frame_features(&zones[2], &zones[1], &v, jpg, jpg_n, pooled, &io);
    }
    if (st != AICAM_OK) {
        fprintf(stderr, "重算失败 (%s)\n", aicam_status_str(st));
        return 7;
    }

    /* 度量来自记录里的 stage（template.<metric>），不来自命令行：
     * 复现要复现"当时用的口径"，换一个度量重算就不叫复现了 */
    metric = AICAM_METRIC_L2;
    {
        const char *dot = strchr(rec.stage, '.');
        if (dot != NULL && strcmp(dot + 1, "cosine") == 0) {
            metric = AICAM_METRIC_COSINE;
        } else if (dot == NULL || strcmp(dot + 1, "l2") != 0) {
            fprintf(stderr, "记录里的阶段名不可识别：%s\n", rec.stage);
            return 30;
        }
    }
    st = aicam_template_distance(metric, pooled, (const float *)tmpl.data, v.d_model, &dist);
    if (st != AICAM_OK) {
        printf("重新计算距离失败 (%s)\n", aicam_status_str(st));
        return 30;
    }
    rule.verdict = AICAM_VERDICT_HOLD;
    rule.cmp = AICAM_CMP_GE;
    rule.measured = dist;
    rule.limit = rec.limit;
    (void)snprintf(rule.rule_id, sizeof rule.rule_id, "R-template");
    (void)snprintf(rule.clause, sizeof rule.clause, "%s", rec.clause);
    (void)aicam_rule_apply(&rule);
    if (rule.verdict == AICAM_VERDICT_HOLD) {
        (void)aicam_replay_note(&rep, "rule", 0, "重算落到 HOLD");
    }

    /* 帧摘要：按解码后的 RGB 字节算，与出结论时同口径 */
    (void)snprintf(now_hash, sizeof now_hash, "0x%016llx",
                   (unsigned long long)aicam_digest_bytes(io.rgb, io.rgb_count));
    (void)snprintf(detail, sizeof detail, "%s", now_hash);
    (void)aicam_replay_note(&rep, "frame_hash", strcmp(now_hash, rec.frame_hash) == 0, detail);

    /* 特征：逐位比较，容差 0——同一台机器、同一份权重、同一条通路就该逐位相同 */
    st = aicam_replay_features(ft, ft_n, pooled, v.d_model, &max_diff, &n_diff);
    if (st != AICAM_OK) {
        (void)snprintf(detail, sizeof detail, "特征记录不可解析 (%s)", aicam_status_str(st));
        (void)aicam_replay_note(&rep, "features", 0, detail);
    } else {
        (void)snprintf(detail, sizeof detail, "%d 处不同, max|diff|=%.3g", n_diff, max_diff);
        (void)aicam_replay_note(&rep, "features", n_diff == 0, detail);
    }

    (void)snprintf(detail, sizeof detail, "%.9g vs %.9g", dist, rec.measured);
    (void)aicam_replay_note(&rep, "measured", fabs(dist - rec.measured) < 5e-7, detail);
    (void)snprintf(detail, sizeof detail, "%s vs %s", aicam_verdict_str(rule.verdict), rec.verdict);
    (void)aicam_replay_note(&rep, "verdict", strcmp(aicam_verdict_str(rule.verdict), rec.verdict) == 0,
                            detail);

    /* 摘要链：帧 CHW 与塔输出两层，与记录里的链值比 */
    {
        aicam_digest dig;
        aicam_tensor t_chw;
        aicam_tensor t_pool;

        t_chw.dt = AICAM_DT_F32;
        t_chw.ndim = 3;
        t_chw.dim[0] = 3;
        t_chw.dim[1] = v.h;
        t_chw.dim[2] = v.w;
        t_chw.dim[3] = 0;
        t_chw.count = io.chw_count;
        t_chw.data = (void *)io.chw;
        t_pool.dt = AICAM_DT_F32;
        t_pool.ndim = 1;
        t_pool.dim[0] = v.d_model;
        t_pool.dim[1] = 0;
        t_pool.dim[2] = 0;
        t_pool.dim[3] = 0;
        t_pool.count = (size_t)v.d_model;
        t_pool.data = pooled;
        (void)memset(&dig, 0, sizeof dig);
        st = aicam_digest_init(&zones[1], 8, &dig);
        if (st == AICAM_OK) {
            st = aicam_digest_add(&dig, "frame.chw", &t_chw);
        }
        if (st == AICAM_OK) {
            st = aicam_digest_add(&dig, "tower.pooled", &t_pool);
        }
        if (st != AICAM_OK) {
            (void)aicam_replay_note(&rep, "tensor_chain", 0, "重算摘要失败");
        } else {
            (void)snprintf(now_chain, sizeof now_chain, "0x%016llx",
                           (unsigned long long)aicam_digest_chain(&dig));
            (void)aicam_replay_note(&rep, "tensor_chain",
                                    strcmp(now_chain, rec.tensor_chain) == 0, now_chain);
        }
    }

    /* 模板摘要：包里的十六进制串必须等于当前模板的 SHA-256
     * 这一项最容易暴露"换了模板还拿旧包解释结论" */
    aicam_sha256((const void *)tmpl.data, (size_t)v.d_model * sizeof(float), tmpl_sha);
    for (i = 0; i < 32; i++) {
        (void)snprintf(tmpl_hex + (size_t)i * 2u, 3u, "%02x", tmpl_sha[i]);
    }
    st = AICAM_ERR_FORMAT;
    if (ts_n >= 64u && strncmp((const char *)ts, tmpl_hex, 64u) == 0) {
        st = AICAM_OK;
    }
    (void)snprintf(detail, sizeof detail, "%.16s…", (const char *)ts);
    (void)aicam_replay_note(&rep, "template.sha256", st == AICAM_OK, detail);

    /* B-05：权重指纹。包里存了 weights.sha256 就必须等于手上这份权重文件——
     * 这一项比"重算出来不一样"更早给出结论：先排除"根本不是同一份权重"。 */
    {
        const uint8_t *ws = NULL;
        size_t         ws_n = 0;

        if (aicam_pack_get(pbuf, plen, "weights.sha256", &ws, &ws_n) == AICAM_OK) {
            int ok = aicam_fp_match((const char *)ws, ws_n, wmap.base, wmap.len);

            (void)snprintf(detail, sizeof detail, "%.16s… vs %.16s…", (const char *)ws,
                           g_weight_hex);
            if (aicam_replay_note(&rep, "weights.sha256", ok, detail) != AICAM_OK) {
                fprintf(stderr, "复现报告的条目数超上限（%d），这一项没能记录——拒绝出结论\n",
                        AICAM_REPLAY_MAX);
                return 30;
            }
        } else {
            /* 旧包没有这一条：不判失败，但如实说"未记录"——
             * 让审计能看到"这份包证明不了权重"，而不是以为它证明了 */
            (void)aicam_replay_note(&rep, "weights.sha256", 1, "包内未记录（旧格式）");
        }
    }
    /* 记录自带的 weight_sha256（新记录才有）与手上权重比：包被换过、记录没换过都会被这条抓住。
     * 这里用带边界的查找，不用 strstr：包里的条目数据没有结尾 NUL，
     * strstr 会读到下一个条目的头部，那不是"解析"，是碰运气。 */
    {
        static const char pat[] = "\"weight_sha256\":\"";
        size_t            pl = sizeof pat - 1u;
        const char       *wp = NULL;
        size_t            pos;

        for (pos = 0u; pos + pl <= js_n; pos++) {
            if (memcmp(js + pos, pat, pl) == 0) {
                wp = (const char *)js + pos + pl;
                if (pos + pl + 64u > js_n) {
                    wp = NULL;
                }
                break;
            }
        }
        if (wp != NULL) {
            (void)snprintf(detail, sizeof detail, "%.16s…", wp);
            if (aicam_replay_note(&rep, "decision.weight", strncmp(wp, g_weight_hex, 64u) == 0,
                                  detail) != AICAM_OK) {
                fprintf(stderr, "复现报告的条目数超上限（%d），这一项没能记录——拒绝出结论\n",
                        AICAM_REPLAY_MAX);
                return 30;
            }
        }
    }

    printf("pack           : %s (%zu bytes)\n", pack_path, plen);
    printf("recorded       : verdict=%s measured=%.9g limit=%.9g clause=%s stage=%s\n",
           rec.verdict, rec.measured, rec.limit, rec.clause, rec.stage);
    printf("recomputed     : verdict=%s measured=%.9g\n", aicam_verdict_str(rule.verdict), dist);
    for (i = 0; i < rep.count; i++) {
        printf("  [%s] %-16s %s\n", rep.items[i].ok ? "OK" : "差异", rep.items[i].name,
               rep.items[i].detail);
    }
    (void)aicam_filemap_close(&wmap);
    (void)aicam_filemap_close(&tmap);
    if (rep.all_ok) {
        printf("result         : 复现一致（%d 项）\n", rep.count);
        return 0;
    }
    for (i = 0; i < rep.count; i++) {
        if (!rep.items[i].ok) {
            printf("result         : 复现失败，首处差异 = %s\n", rep.items[i].name);
            break;
        }
    }
    return 30;
}

/* 取出 --roi=<x,y,w,h>。位置无关，只接受这一个写法；解析失败直接中止，
 * 不做"看起来像坐标就当坐标"的宽容——ROI 属于标准，含糊等于改变判定口径。 */
static int pick_roi(int argc, char **argv, aicam_roi *roi, char *txt, size_t cap)
{
    int i;

    for (i = 2; i < argc; i++) {
        if (strncmp(argv[i], "--roi=", 6) == 0) {
            aicam_status st = aicam_roi_parse(argv[i] + 6, roi);
            if (st != AICAM_OK) {
                fprintf(stderr, "ROI 无效：%s（需要 x,y,w,h，0..1 相对坐标，x+w≤1、y+h≤1）\n",
                        argv[i] + 6);
                return -1;
            }
            if (aicam_roi_is_full(roi)) {
                return 0;   /* 全帧：按没有 ROI 处理 */
            }
            if (aicam_roi_format(roi, txt, cap) != AICAM_OK) {
                fprintf(stderr, "ROI 文本过长\n");
                return -1;
            }
            return 1;
        }
    }
    return 0;
}

/* --pack-light：包里只放帧的 SHA-256、不放原帧字节（B-09 容量口径）。
 * 千帧批次×多条款，原帧字节会把证据目录顶到几十 GB；而"这帧没被换过"用一条摘要
 * 同样能证——只是这种包不能重跑前向，只能核完整性。所以必须由调用者显式选择，
 * 不能因为"目录快满了"就自动降级：降级会让同一批包有的能复现、有的不能。 */
/* （原 pick_pack_light 已由 take_flags 取代：--pack-light 在入口统一摘取） */

/* 把带值的开关从 argv 里"摘"出来，位置参数因此回到干净的 2..N。
 *
 * 为什么不在各子命令里各自扫描：--rules/--batch/--judge 的可选位置参数是
 * "不以 -- 开头就算位置参数"，一旦开关带值（--pack-keep 3），那个 3 会被当成目录名，
 * 结果是"包写到了名为 3 的文件夹里"——不报错，但审计找不到包。
 * 这里统一摘除，后面所有子命令只看到位置参数。 */
static void take_flags(int *argc, char **argv)
{
    int i;
    int w = 1;

    for (i = 1; i < *argc; i++) {
        if (strcmp(argv[i], "--pack-light") == 0) {
            g_pack_light = 1;
            continue;
        }
        if (strcmp(argv[i], "--pack-keep") == 0 && i + 1 < *argc) {
            g_pack_keep = atoi(argv[++i]);
            continue;
        }
        if (strcmp(argv[i], "--pack-max-mb") == 0 && i + 1 < *argc) {
            g_pack_max_mb = atoi(argv[++i]);
            continue;
        }
        if (strncmp(argv[i], "--roi=", 6) == 0) {
            continue;   /* pick_roi 已经取走，留着会干扰位置参数 */
        }
        if (strcmp(argv[i], "--skip-bad") == 0) {
            g_skip_bad = 1;
            continue;
        }
        if (strcmp(argv[i], "--push") == 0 && i + 1 < *argc) {
            (void)snprintf(g_push_url, sizeof g_push_url, "%s", argv[++i]);
            continue;
        }
        if (strcmp(argv[i], "--spool") == 0 && i + 1 < *argc) {
            (void)snprintf(g_spool_dir, sizeof g_spool_dir, "%s", argv[++i]);
            continue;
        }
        if (strcmp(argv[i], "--push-timeout-ms") == 0 && i + 1 < *argc) {
            g_push_timeout_ms = atoi(argv[++i]);
            if (g_push_timeout_ms < 100) {
                g_push_timeout_ms = 100;
            }
            continue;
        }
        argv[w++] = argv[i];
    }
    *argc = w;
}

/* 一条记录的投递（D-01）。三条与现场对齐的口径：
 *
 * 1. 没给 --push 就什么都不做（不给客户现场留"默认联网"的行为）；
 * 2. 投递失败不改变结论、不丢记录：原行追加到 <spool>/push-spool.jsonl；
 * 3. 失败只在第一次说一次原因，后面只计数——网关断了会连挂几百条，
 *    刷屏的日志等于没有日志。
 */
static void push_record(const char *json)
{
    aicam_status st;

    if (!g_push_on || json == NULL) {
        return;
    }
    st = aicam_push_post(&g_push_target, json, strlen(json), g_push_timeout_ms);
    if (st == AICAM_OK) {
        g_push_sent++;
        return;
    }
    if (aicam_push_spool(g_spool_dir, json, strlen(json)) == AICAM_OK) {
        g_push_buffered++;
    }
    if (!g_push_error_shown) {
        g_push_error_shown = 1;
        fprintf(stderr,
                "推送失败（%s）：记录不丢，已缓存到 %s/push-spool.jsonl；"
                "恢复后用 --spool-flush 补投\n",
                aicam_status_str(st), g_spool_dir);
    }
}

/* 补投缓存：按行读、逐条投；投成功的行不再写回，失败的行原样保留（顺序不变）。
 * 重写用临时文件 + rename，避免"写到一半断电"把缓存清空。 */
static int cmd_spool_flush(const char *dir)
{
    char  path[AICAM_PUSH_PATH_CAP + 96];
    char  tmp[AICAM_PUSH_PATH_CAP + 100];
    char  line[4096];
    FILE *in;
    FILE *out;
    int   sent = 0;
    int   kept = 0;
    int   total = 0;

    if (!g_push_on) {
        fprintf(stderr, "补投需要接收地址：加 --push http://host:port/path\n");
        return 1;
    }
    if (snprintf(path, sizeof path, "%s/push-spool.jsonl", dir) >= (int)sizeof path
        || snprintf(tmp, sizeof tmp, "%s.pushing", path) >= (int)sizeof tmp) {
        fprintf(stderr, "缓存路径过长\n");
        return 1;
    }
    in = fopen(path, "r");
    if (in == NULL) {
        fprintf(stderr, "没有缓存文件：%s（说明上一批记录都已送达）\n", path);
        return 0;
    }
    out = fopen(tmp, "w");
    if (out == NULL) {
        (void)fclose(in);
        fprintf(stderr, "缓存目录不可写：%s\n", dir);
        return 2;
    }
    while (fgets(line, sizeof line, in) != NULL) {
        size_t n = strlen(line);
        int    nl = (n > 0u && line[n - 1u] == '\n') ? 1 : 0;

        total++;
        if (nl) {
            line[--n] = '\0';
        }
        if (aicam_push_post(&g_push_target, line, n, g_push_timeout_ms) == AICAM_OK) {
            sent++;
            continue;
        }
        (void)fprintf(out, "%s%s", line, nl ? "\n" : "");
        kept++;
    }
    (void)fclose(in);
    if (fclose(out) != 0) {
        fprintf(stderr, "写回缓存失败：%s\n", tmp);
        return 2;
    }
    if (kept == 0) {
        (void)remove(path);
        (void)remove(tmp);
    } else if (rename(tmp, path) != 0) {
        fprintf(stderr, "缓存回写失败：%s\n", tmp);
        return 2;
    }
    printf("spool          : %s\n", dir);
    printf("total          : %d 条\n", total);
    printf("sent           : %d 条（已送达，从缓存移除）\n", sent);
    printf("kept           : %d 条（仍失败，原顺序保留）\n", kept);
    return (kept == 0) ? 0 : 22;
}

/* 包的维护入口（B-08）：只按显式上限删自己的 .evp，别的文件一律不碰。
 * 单独做成子命令，是为了让"删包"这件事能从命令行审计到，而不是埋在批次里。 */
static int cmd_pack_prune(const char *dir)
{
    aicam_pack_policy pol;
    int               before_n = 0;
    int               after_n = 0;
    long long         before_b = 0;
    long long         after_b = 0;
    int               removed = 0;
    aicam_status      st;

    pol.keep_max = g_pack_keep;
    pol.max_bytes = (long long)g_pack_max_mb * 1024LL * 1024LL;
    if (pol.keep_max <= 0 && pol.max_bytes <= 0) {
        fprintf(stderr, "没有给上限：请加 --pack-keep <份数> 或 --pack-max-mb <MB>\n");
        return 1;
    }
    st = aicam_pack_dir_bytes(dir, &before_n, &before_b);
    if (st != AICAM_OK) {
        fprintf(stderr, "目录打不开: %s\n", dir);
        return 2;
    }
    st = aicam_pack_rotate(dir, &pol, &removed);
    if (st != AICAM_OK) {
        fprintf(stderr, "滚动失败（已删 %d 份，目录 %s）\n", removed, dir);
        return 3;
    }
    (void)aicam_pack_dir_bytes(dir, &after_n, &after_b);
    printf("dir            : %s\n", dir);
    printf("before         : %d 份 / %lld 字节\n", before_n, before_b);
    printf("after          : %d 份 / %lld 字节\n", after_n, after_b);
    printf("removed        : %d 份（上限 keep=%d, max=%d MB）\n", removed, pol.keep_max,
           g_pack_max_mb);
    return 0;
}

/* 过滤掉 --roi= 参数后的第 n 个位置参数（用于判官的可选 out.evp） */
static const char *arg_at(int argc, char **argv, int n)
{
    int seen = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--roi=", 6) == 0 || strcmp(argv[i], "--pack-light") == 0) {
            continue;
        }
        if (seen == n) {
            return argv[i];
        }
        seen++;
    }
    return NULL;
}

static int dispatch(int argc, char **argv)
{
    aicam_roi roi;
    char      roi_txt[64];
    int       has_roi;

    has_roi = pick_roi(argc, argv, &roi, roi_txt, sizeof roi_txt);
    if (has_roi < 0) {
        return 1;
    }
    take_flags(&argc, argv);
    if (g_spool_dir[0] == '\0') {
        (void)snprintf(g_spool_dir, sizeof g_spool_dir, "var/spool");
    }
    if (g_push_url[0] != '\0') {
        if (aicam_push_parse(g_push_url, &g_push_target) != AICAM_OK) {
            fprintf(stderr, "推送地址不成立: %s（只支持 http://host[:port][/path]）\n", g_push_url);
            return 1;
        }
        g_push_on = 1;
    }
    if (argc >= 2 && strcmp(argv[1], "--spool-flush") == 0) {
        return cmd_spool_flush((argc >= 3) ? argv[2] : g_spool_dir);
    }
    if (argc >= 2 && strcmp(argv[1], "--fingerprint") == 0) {
        return cmd_fingerprint((argc >= 3) ? argv[2] : NULL);
    }
    if (argc >= 3 && strcmp(argv[1], "--pack-prune") == 0) {
        return cmd_pack_prune(argv[2]);
    }
    if (argc >= 5 && strcmp(argv[1], "--bench-gemm") == 0) {
        return cmd_bench_gemm(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]),
                              (argc >= 6) ? atoi(argv[5]) : 20);
    }
    if (argc >= 2 && strcmp(argv[1], "--selftest") == 0) {
        return cmd_selftest();
    }
    if (argc >= 3 && strcmp(argv[1], "--decode") == 0) {
        return cmd_decode(argv[2]);
    }
    if (argc >= 5 && strcmp(argv[1], "--prep") == 0) {
        int tw = atoi(argv[3]);
        int th = atoi(argv[4]);
        return cmd_prep(argv[2], tw, th);
    }
    if (argc >= 5 && strcmp(argv[1], "--digest") == 0) {
        int tw = atoi(argv[3]);
        int th = atoi(argv[4]);
        return cmd_digest(argv[2], tw, th);
    }
    if (argc >= 6 && strcmp(argv[1], "--evidence") == 0) {
        int tw = atoi(argv[3]);
        int th = atoi(argv[4]);
        return cmd_evidence(argv[2], tw, th, argv[5]);
    }
    if (argc >= 3 && strcmp(argv[1], "--verify") == 0) {
        return cmd_verify(argv[2]);
    }
    if (argc >= 4 && strcmp(argv[1], "--features") == 0) {
        return cmd_features(argv[2], argv[3], (has_roi > 0) ? &roi : NULL,
                            (has_roi > 0) ? roi_txt : NULL);
    }
    if (argc >= 7 && strcmp(argv[1], "--judge") == 0) {
        const char *out_pack = arg_at(argc, argv, 7);
        return cmd_judge(argv[2], argv[3], argv[4], argv[5], atof(argv[6]), argv[7], out_pack,
                         (has_roi > 0) ? &roi : NULL, (has_roi > 0) ? roi_txt : NULL);
    }
    if (argc >= 5 && strcmp(argv[1], "--replay") == 0) {
        const char *fr = (argc >= 6 && strncmp(argv[5], "--", 2) != 0) ? argv[5] : NULL;
        return cmd_replay(argv[2], argv[3], argv[4], fr);
    }
    if (argc >= 4 && strcmp(argv[1], "--diff") == 0) {
        return cmd_diff(argv[2], argv[3]);
    }
    if (argc >= 5 && strcmp(argv[1], "--rules") == 0) {
        /* 可选参数按"不以 -- 开头"判：这样 --pack-light 写在中间也不会被当成目录名 */
        const char *pd = (argc >= 6 && strncmp(argv[5], "--", 2) != 0) ? argv[5] : NULL;
        return cmd_rules(argv[2], argv[3], argv[4], pd, (has_roi > 0) ? &roi : NULL);
    }
    if (argc >= 5 && strcmp(argv[1], "--batch") == 0) {
        const char *oj = (argc >= 6 && strncmp(argv[5], "--", 2) != 0) ? argv[5] : NULL;
        const char *pd = (argc >= 7 && strncmp(argv[6], "--", 2) != 0) ? argv[6] : NULL;
        return cmd_batch(argv[2], argv[3], argv[4], oj, pd, 1, (has_roi > 0) ? &roi : NULL);
    }
    /* 浸泡：同一进程重复整批，门禁是"内存不增长"（A-12 第三条）。轮数必须显式给，
     * 不给默认值——8 小时这个口径得按客户的帧率折算成轮数，不能由程序猜。 */
    if (argc >= 6 && strcmp(argv[1], "--soak") == 0) {
        char *end = NULL;
        long  rounds = strtol(argv[5], &end, 10);

        if (end == NULL || *end != '\0' || rounds < 1 || rounds > 100000L) {
            fprintf(stderr, "浸泡轮数无效: %s（请给 1–100000 的整数）\n", argv[5]);
            return 1;
        }
        return cmd_batch(argv[2], argv[3], argv[4], NULL, NULL, (int)rounds,
                         (has_roi > 0) ? &roi : NULL);
    }
    fprintf(stderr,
            "用法:\n"
            "  aicam --fingerprint [w.aicw]  环境指纹（指令集、核数、微码、编译器、竞技场）；\n"
            "                               给了权重则一并打印其 SHA-256（B-05/B-06）\n"
            "  aicam --selftest             启动自检：指令集门槛、四区切分、核绑定、时钟\n"
            "  aicam --decode <file>        单帧解码：尺寸、耗时、RGB 校验和\n"
            "  aicam --prep <file> <W> <H>     解码→缩放→归一化：张量范围与校验和\n"
            "  aicam --digest <file> <W> <H>   逐层摘要链：每层指纹与链值（B-04）\n"
            "  aicam --evidence <file> <W> <H> <out>  证据包：帧+摘要链+口径（B-06）\n"
            "  aicam --verify <pack|dir>   离线校验证据包：逐条摘要与 manifest；给目录则逐份校验并汇总\n"
            "  aicam --features <w.aicw> <img>  权重容器+一帧 → 视觉塔特征向量与指纹\n"
            "  aicam --judge <w.aicw> <tmpl.aicw> <img> <l2|cosine> <阈值> <条款号> [out.evp]\n"
            "                               模板比对 → 结论 + JSON 记录（可选证据包）\n"
            "  aicam --replay <pack.evp> <w.aicw> <tmpl.aicw> [frame.jpg]\n"
            "                               复现器：重算证据包里的结论，逐项报告差异（B-10）；\n"
            "                               轻包（--pack-light）需给原帧，先核对 frame.sha256\n"
            "  aicam --rules <rules.txt> <w.aicw> <img> [packdir]\n"
            "                               规则集判定：每条规则一行 JSON，条款与阈值取自文件；\n"
            "                               给了 packdir 则每条条款各写一份证据包（A-11/B-06）\n"
            "  aicam --batch <rules.txt> <w.aicw> <list.txt> [out.jsonl] [packdir]\n"
            "                               批次复核：清单逐帧跑，出 JSONL 与实测 P50/P95；给 packdir 则\n"
            "                               只对 NG 条款各出一份证据包（A-12/B-06）\n"
            "  aicam --diff <a.evp> <b.evp> 对拍：两个证据包差在哪一阶段（B-11）\n"
            "  aicam --diff <dirA> <dirB>   批对批对拍：按包名配对，逐对给阶段、缺包点名（C-03）\n"
            "  aicam --soak <rules.txt> <w.aicw> <list.txt> <轮数>\n"
            "                               浸泡：同一进程重复整批，只报内存增量（A-12 第三条门禁）；\n"
            "                               不落盘、不打印逐帧记录；增量超过 4MB 或读不到读数即 rc=1\n"
            "  aicam --bench-gemm <M> <K> <N> [迭代]\n"
            "                               GEMM 基准：参考实现与 AVX2 逐位比对后比耗时（A-09）\n"
            "  aicam --pack-prune <dir> [--pack-keep N] [--pack-max-mb N]\n"
            "                               包目录维护：按上限删最旧的 .evp（B-08）；\n"
            "                               只删 .evp，别的文件一律不碰；两个上限都不给则拒绝执行\n"
            "  任意子命令可加 --roi=<x,y,w,h>（0..1 相对坐标）限定判定的区域（A-06）：\n"
            "  aicam --judge w.aicw t.aicw f.jpg cosine 0.9 4.2 --roi=0.25,0.25,0.5,0.5\n"
            "  出包类子命令（--judge/--rules/--batch）可加：\n"
            "    --pack-light                 只存帧摘要（B-09）\n"
            "    --pack-keep <N>             目录里最多保留 N 份包，超出删最旧（B-08）\n"
            "    --pack-max-mb <N>           目录里 .evp 总字节上限，超出删最旧（B-08）\n"
            "  推送出口（D-01）：判定类子命令可加\n"
            "    --push http://host:port/path  每条记录 POST 一次（只支持 http；2xx 视为送达）\n"
            "    --spool <dir>                 投递失败时缓存目录，默认 var/spool\n"
            "    --push-timeout-ms <N>         连接/收发超时，默认 3000\n"
            "    --skip-bad                  批次里坏帧跳过、后续帧照常（D-04 降级；默认关）\n"
            "  aicam --spool-flush [dir] [--push URL]  补投缓存（成功的行移出，失败的原顺序保留）\n");
    return 1;
}

/* 推送结果的统一出口：成功与缓存都报出来，缓存未清空时 rc=22。
 * 22 不覆盖 20/21（NG/HOLD）：先看结论，再看送达——把"没送达"当成功是最危险的失败。 */
int main(int argc, char **argv)
{
    int rc;

    rc = dispatch(argc, argv);
    if (g_push_on) {
        printf("push           : 提交 %d 条 / 缓存 %d 条（%s）\n",
               g_push_sent, g_push_buffered, g_spool_dir);
        if (g_push_buffered > 0) {
            rc = 22;
        }
    }
    return rc;
}
