/* test/unit/test_arena.c —— A-01 的验收测试
 *
 * 验收判据（对应 WBS A-01）：
 *   1. 任意合法对齐请求返回的地址都满足对齐要求；
 *   2. 非法入参返回 NULL 而不是崩溃，零字节申请被拒绝；
 *   3. 预算不足返回 NULL，且 used 不前进（不允许“部分分配”）；
 *   4. 子区完全落在父区之内，四区互不越界；
 *   5. 全过程动态分配次数为零。
 */
#include "host/arena.h"
#include "host/clock.h"
#include "harness.h"

extern long aicam_test_alloc_calls(void);

static AICAM_ALIGNED(64) unsigned char g_mem[32768];
static unsigned char g_raw[32768 + 128];

static int is_aligned(const void *p, size_t align)
{
    return ((uintptr_t)p & (uintptr_t)(align - 1u)) == 0u;
}

static int inside(const void *p, const void *base, size_t size)
{
    uintptr_t a = (uintptr_t)p;
    uintptr_t b = (uintptr_t)base;
    return a >= b && a < b + size;
}

int main(void)
{
    aicam_arena root;
    aicam_arena weights;
    aicam_arena activations;
    aicam_arena frames;
    aicam_arena evidence;
    void *p;
    long alloc_before;

    /* 先触发一次输出缓冲区的惰性分配，避免它被算进下面的窗口 */
    fprintf(stderr, "warmup\n");

    CHECK_EQ_INT(aicam_arena_init(&root, g_mem, sizeof g_mem), AICAM_OK);
    CHECK(is_aligned(root.base, 64));
    CHECK_EQ_INT(aicam_arena_used(&root), 0);

    /* 未对齐的裸内存也要能初始化，并自动完成对齐 */
    CHECK_EQ_INT(aicam_arena_init(&root, g_raw + 3, 4096), AICAM_OK);
    CHECK(is_aligned(root.base, 64));

    CHECK_EQ_INT(aicam_arena_init(&root, g_mem, sizeof g_mem), AICAM_OK);

    /* 非法入参 */
    CHECK(aicam_arena_alloc(&root, 0, 64) == NULL);
    CHECK(aicam_arena_alloc(&root, 16, 0) == NULL);
    CHECK(aicam_arena_alloc(&root, 16, 48) == NULL); /* 非 2 的幂 */
    CHECK(aicam_arena_alloc(NULL, 16, 64) == NULL);

    /* 正常分配与对齐，多种对齐值都要成立 */
    alloc_before = aicam_test_alloc_calls();

    p = aicam_arena_alloc(&root, 100, 64);
    CHECK(p != NULL);
    CHECK(is_aligned(p, 64));

    p = aicam_arena_alloc(&root, 33, 128);
    CHECK(p != NULL);
    CHECK(is_aligned(p, 128));

    p = aicam_arena_alloc(&root, 1, 1);
    CHECK(p != NULL);

    p = aicam_arena_alloc(&root, 4096, 4096);
    CHECK(p != NULL);
    CHECK(is_aligned(p, 4096));

    /* 子区：四区互不越界，且依次递进 */
    CHECK_EQ_INT(aicam_arena_sub(&root, 1024, &weights), AICAM_OK);
    CHECK_EQ_INT(aicam_arena_sub(&root, 1024, &activations), AICAM_OK);
    CHECK_EQ_INT(aicam_arena_sub(&root, 1024, &frames), AICAM_OK);
    CHECK_EQ_INT(aicam_arena_sub(&root, 1024, &evidence), AICAM_OK);

    CHECK(inside(weights.base, root.base, root.size));
    CHECK(inside(frames.base, root.base, root.size));
    CHECK((uintptr_t)activations.base >= (uintptr_t)weights.base + 1024u);
    CHECK((uintptr_t)evidence.base >= (uintptr_t)frames.base + 1024u);
    CHECK_EQ_INT(aicam_arena_used(&weights), 0);
    CHECK_EQ_INT(aicam_arena_left(&weights), 1024);

    /* 预算不足：返回 NULL 且 used 不前进 */
    {
        size_t before = aicam_arena_used(&root);
        p = aicam_arena_alloc(&root, 1000000, 64);
        CHECK(p == NULL);
        CHECK_EQ_INT(aicam_arena_used(&root), before);
    }

    /* 子区内部耗尽同样返回 NULL */
    CHECK(aicam_arena_alloc(&weights, 2048, 64) == NULL);

    /* 全窗口内零动态分配 */
    CHECK_EQ_INT(aicam_test_alloc_calls() - alloc_before, 0);

    /* 复位后可从同一地址重新推进 */
    aicam_arena_reset(&weights);
    CHECK_EQ_INT(aicam_arena_used(&weights), 0);
    p = aicam_arena_alloc(&weights, 64, 64);
    CHECK(p != NULL);
    CHECK_EQ_INT((uintptr_t)p, (uintptr_t)weights.base);

    /* 时钟单调 */
    {
        aicam_ns t0 = aicam_now_ns();
        aicam_ns t1 = aicam_now_ns();
        CHECK(t1 >= t0);
        CHECK(t0 > 0);
    }

    CHECK_SUMMARY("test_arena");
}
