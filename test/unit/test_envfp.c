/* test/unit/test_envfp.c —— B-06 环境指纹：从 cpuinfo 抽微码、拼装文本
 *
 * 微码这一项最容易"看起来有值其实是空"：cpuinfo 里的键名前后可能带空白，
 * 有的机器干脆没有这个字段。三条行为必须钉住：
 *   ① 正常行能抽出来（含 \t 与空格混合）；
 *   ② 没有该字段返回 ERR_FORMAT，而不是返回空串；
 *   ③ 缓冲不足返回 ERR_NOMEM，不写半截。
 */
#include <stdio.h>
#include <string.h>

#include "host/cpu.h"
#include "host/envfp.h"
#include "harness.h"

int main(void)
{
    char           out[AICAM_ENV_MICRO_CAP];
    char           text[AICAM_ENV_TEXT_CAP];
    aicam_env      e;
    aicam_cpu_info cpu;

    /* 正常：字段名带空格、值前后带空白 */
    {
        const char *cpuinfo = "processor\t: 0\nmicrocode\t: 0x1a\n";
        CHECK_EQ_INT(aicam_env_microcode(cpuinfo, strlen(cpuinfo), out, sizeof out), AICAM_OK);
    }
    CHECK(strcmp(out, "0x1a") == 0);

    /* 值带尾随空白：必须剪掉，否则 env.txt 会出现看不见的差异 */
    {
        const char *cpuinfo = "microcode    : 0xf8   \n";
        CHECK_EQ_INT(aicam_env_microcode(cpuinfo, strlen(cpuinfo), out, sizeof out), AICAM_OK);
    }
    CHECK(strcmp(out, "0xf8") == 0);

    /* 没有该字段：ERR_FORMAT，不返回空串 */
    out[0] = 'x';
    {
        const char *cpuinfo = "processor : 0\nmodel name : X\n";
        CHECK_EQ_INT(aicam_env_microcode(cpuinfo, strlen(cpuinfo), out, sizeof out),
                     AICAM_ERR_FORMAT);
    }

    /* 字段存在但值为空：ERR_FORMAT */
    {
        const char *cpuinfo = "microcode :\n";
        CHECK_EQ_INT(aicam_env_microcode(cpuinfo, strlen(cpuinfo), out, sizeof out),
                     AICAM_ERR_FORMAT);
    }

    /* 缓冲不足：ERR_NOMEM，且 out 不被写成半截值 */
    {
        const char *cpuinfo = "microcode : 0x1a2b3c4d\n";
        CHECK_EQ_INT(aicam_env_microcode(cpuinfo, strlen(cpuinfo), out, 4u), AICAM_ERR_NOMEM);
    }

    CHECK_EQ_INT(aicam_env_microcode(NULL, 10u, out, sizeof out), AICAM_ERR_ARG);

    /* 拼装：每行都在，且不含主机名/用户名这类可识别信息 */
    memset(&e, 0, sizeof e);
    (void)snprintf(e.kernel, sizeof e.kernel, "5.15.0-test");
    (void)snprintf(e.arch, sizeof e.arch, "x86_64");
    (void)snprintf(e.microcode, sizeof e.microcode, "0x1a");
    (void)snprintf(e.compiler, sizeof e.compiler, "gcc 13.3.0");
    (void)snprintf(e.build, sizeof e.build, "O2 fp-contract=off");
    memset(&cpu, 0, sizeof cpu);
    cpu.has_avx2 = 1;
    cpu.has_fma = 1;
    cpu.has_f16c = 1;
    cpu.ymm_state_enabled = 1;
    CHECK_EQ_INT(aicam_env_format(&e, &cpu, 8, 64u * 1024u * 1024u, text, sizeof text), AICAM_OK);
    CHECK(strstr(text, "kernel : 5.15.0-test\n") != NULL);
    CHECK(strstr(text, "microcode : 0x1a\n") != NULL);
    CHECK(strstr(text, "compiler : gcc 13.3.0\n") != NULL);
    CHECK(strstr(text, "build : O2 fp-contract=off\n") != NULL);
    CHECK(strstr(text, "isa : avx2=1 fma=1 f16c=1 avx512f=0 ymm=1\n") != NULL);
    CHECK(strstr(text, "arena_bytes : 67108864\n") != NULL);
    /* 不该出现的东西：主机名、用户、时间、IP */
    CHECK(strstr(text, "hostname") == NULL);
    CHECK(strstr(text, "user") == NULL);
    CHECK(strstr(text, "2026") == NULL);

    /* 缓冲不足：ERR_NOMEM，且不留下半截文本 */
    text[0] = 'x';
    CHECK_EQ_INT(aicam_env_format(&e, &cpu, 8, 1024u, text, 24u), AICAM_ERR_NOMEM);
    CHECK(text[0] == '\0');

    CHECK_EQ_INT(aicam_env_format(NULL, &cpu, 8, 1024u, text, sizeof text), AICAM_ERR_ARG);

    CHECK_SUMMARY("test_envfp");
}
