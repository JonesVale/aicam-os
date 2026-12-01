/* test/unit/harness.h —— 极简测试框架
 * 不做断言美化，只做三件事：断言、计数、以非零码退出。
 * 非零退出是 CI 与回归脚本唯一的判据，因此失败必须立刻停。
 */
#ifndef AICAM_TEST_HARNESS_H
#define AICAM_TEST_HARNESS_H

#include <stdio.h>
#include <stdlib.h>

static int g_check_total = 0;
static int g_check_failed = 0;

#define CHECK(cond)                                                           \
    do {                                                                      \
        g_check_total++;                                                      \
        if (!(cond)) {                                                        \
            g_check_failed++;                                                 \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                     \
    } while (0)

#define CHECK_EQ_INT(got, want)                                               \
    do {                                                                      \
        g_check_total++;                                                      \
        long long _g = (long long)(got);                                      \
        long long _w = (long long)(want);                                     \
        if (_g != _w) {                                                       \
            g_check_failed++;                                                 \
            fprintf(stderr, "FAIL %s:%d  %s == %s  (got %lld, want %lld)\n",  \
                    __FILE__, __LINE__, #got, #want, _g, _w);                 \
        }                                                                     \
    } while (0)

#define CHECK_SUMMARY(name)                                                   \
    do {                                                                      \
        fprintf(stderr, "%s: %d checks, %d failed\n",                          \
                (name), g_check_total, g_check_failed);                        \
        return g_check_failed == 0 ? 0 : 1;                                    \
    } while (0)

#endif /* AICAM_TEST_HARNESS_H */
