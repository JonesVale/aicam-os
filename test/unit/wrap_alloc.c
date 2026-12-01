/* test/unit/wrap_alloc.c —— 统计动态分配次数
 * 链接时用 -Wl,--wrap=malloc 把库调用换成本文件的计数版本，
 * 从而能用外部观测证明“判定路径零动态分配”，而不是靠代码评审保证。
 */
#include <stddef.h>
#include <stdlib.h>

extern void *__real_malloc(size_t n);
extern void *__real_calloc(size_t n, size_t m);
extern void *__real_realloc(void *p, size_t n);
extern void  __real_free(void *p);

/* 链接期替换符号，签名由 ld --wrap 约定，不是普通 API */
void *__wrap_malloc(size_t n);
void *__wrap_calloc(size_t n, size_t m);
void *__wrap_realloc(void *p, size_t n);
void  __wrap_free(void *p);
long  aicam_test_alloc_calls(void);

static long g_calls = 0;

void *__wrap_malloc(size_t n)
{
    g_calls++;
    return __real_malloc(n);
}

void *__wrap_calloc(size_t n, size_t m)
{
    g_calls++;
    return __real_calloc(n, m);
}

void *__wrap_realloc(void *p, size_t n)
{
    g_calls++;
    return __real_realloc(p, n);
}

void __wrap_free(void *p)
{
    g_calls++;
    __real_free(p);
}

long aicam_test_alloc_calls(void)
{
    return g_calls;
}
