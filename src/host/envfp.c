/* host/envfp.c — B-06 环境指纹 */
#include "host/envfp.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

/* 编译期常量：编译器与优化档写死在二进制里，不靠运行期读环境变量，
 * 这样“同一份二进制”在客户现场与在我们这里报出来的值必然一致。 */
#ifndef __VERSION__
#define AICAM_COMPILER_ID "unknown"
#else
#define AICAM_COMPILER_ID __VERSION__
#endif

aicam_status aicam_env_microcode(const char *text, size_t len, char *out, size_t cap)
{
    size_t i = 0u;

    if (text == NULL || out == NULL || cap == 0u) {
        return AICAM_ERR_ARG;
    }
    while (i < len) {
        size_t start = i;
        size_t key_end;
        size_t vstart;
        size_t vlen;

        while (i < len && text[i] != '\n') {
            i++;
        }
        key_end = start;
        while (key_end < i && text[key_end] != ':') {
            key_end++;
        }
        if (key_end >= i) {
            i++;   /* 没有冒号的行（空行等）跳过 */
            continue;
        }
        /* 键名两侧空白都去掉再比，避免 "microcode\t: " 这种写法漏掉 */
        {
            size_t ks = start;
            size_t ke = key_end;
            while (ks < ke && isspace((unsigned char)text[ks])) {
                ks++;
            }
            while (ke > ks && isspace((unsigned char)text[ke - 1u])) {
                ke--;
            }
            if (ke - ks != 9u || memcmp(text + ks, "microcode", 9u) != 0) {
                i++;
                continue;
            }
        }
        vstart = key_end + 1u;
        while (vstart < i && isspace((unsigned char)text[vstart])) {
            vstart++;
        }
        {
            size_t ve = i;
            while (ve > vstart && isspace((unsigned char)text[ve - 1u])) {
                ve--;
            }
            vlen = ve - vstart;
            if (vlen == 0u) {
                return AICAM_ERR_FORMAT;
            }
            if (vlen + 1u > cap) {
                return AICAM_ERR_NOMEM;
            }
            (void)memcpy(out, text + vstart, vlen);
            out[vlen] = '\0';
            return AICAM_OK;
        }
    }
    return AICAM_ERR_FORMAT;
}

static void copy_bounded(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (cap == 0u) {
        return;
    }
    n = strlen(src);
    if (n + 1u > cap) {
        n = cap - 1u;   /* 编译器串可能很长：截断只影响可读性，不影响比对（它是常量） */
    }
    (void)memcpy(dst, src, n);
    dst[n] = '\0';
}

void aicam_env_collect(aicam_env *e)
{
    struct utsname u;
    FILE          *fp;
    char           buf[4096];
    size_t         n = 0u;

    if (e == NULL) {
        return;
    }
    (void)memset(e, 0, sizeof *e);
    if (uname(&u) == 0) {
        copy_bounded(e->kernel, sizeof e->kernel, u.release);
        copy_bounded(e->arch, sizeof e->arch, u.machine);
    } else {
        copy_bounded(e->kernel, sizeof e->kernel, "unknown");
        copy_bounded(e->arch, sizeof e->arch, "unknown");
    }
    copy_bounded(e->compiler, sizeof e->compiler, AICAM_COMPILER_ID);
#ifdef AICAM_BUILD_LEVEL
    copy_bounded(e->build, sizeof e->build, AICAM_BUILD_LEVEL);
#else
    copy_bounded(e->build, sizeof e->build, "unknown");
#endif
    copy_bounded(e->microcode, sizeof e->microcode, "unknown");

    fp = fopen("/proc/cpuinfo", "rb");
    if (fp != NULL) {
        n = fread(buf, 1u, sizeof buf, fp);
        (void)fclose(fp);
        if (n > 0u && aicam_env_microcode(buf, n, e->microcode, sizeof e->microcode) != AICAM_OK) {
            copy_bounded(e->microcode, sizeof e->microcode, "unknown");
        }
    }
}

aicam_status aicam_env_format(const aicam_env *e, const aicam_cpu_info *cpu, int cpus,
                              size_t arena_bytes, char *out, size_t cap)
{
    int n;

    if (e == NULL || cpu == NULL || out == NULL || cap == 0u) {
        return AICAM_ERR_ARG;
    }
    n = snprintf(out, cap,
                 "kernel : %s\n"
                 "arch : %s\n"
                 "microcode : %s\n"
                 "compiler : %s\n"
                 "build : %s\n"
                 "isa : avx2=%d fma=%d f16c=%d avx512f=%d ymm=%d\n"
                 "cores : %d\n"
                 "arena_bytes : %zu\n",
                 e->kernel, e->arch, e->microcode, e->compiler, e->build,
                 cpu->has_avx2, cpu->has_fma, cpu->has_f16c, cpu->has_avx512f,
                 cpu->ymm_state_enabled, cpus, arena_bytes);
    if (n <= 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return AICAM_ERR_NOMEM;
    }
    return AICAM_OK;
}
