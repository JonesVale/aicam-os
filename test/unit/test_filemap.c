/* test/unit/test_filemap.c —— 权重映射的行为钉子
 *
 * 这里要证明的不是"能打开文件"，而是三件会直接影响客户现场的事：
 *  1) 权重的 f32 张量直接指向映射区（零拷贝），竞技场里只留索引；
 *  2) 截断/空文件在加载阶段就被拦住，不会等跑到第 5 层才炸；
 *  3) 关闭是显式的、重复关闭报错，不假装成功。
 */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "host/arena.h"
#include "host/filemap.h"
#include "kernel/tensor.h"
#include "kernel/weights.h"

static AICAM_ALIGNED(64) unsigned char g_mem[2u * 1024u * 1024u];

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) {
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    }
}

/* 手写一个容器：header(16) + 1 条 entry(72) + 64 字节对齐 + payload。
 * 不借 tools 里的 Python 写入器——测试要能在只有编译器的环境里跑。
 * 字段偏移严格按 weights.h：entry 从 +16 起，dtype@+32、ndim@+36、dim@+40、offset@+56、bytes@+64。 */
static long make_container(const char *path, const char *name, int dim0, int dim1, size_t bytes)
{
    FILE    *fp = fopen(path, "wb");
    uint8_t  hdr[16 + 72];
    uint8_t  zero[4096];
    size_t   payload_off = (16u + 72u + 63u) & ~(size_t)63u;
    size_t   written;
    size_t   left = bytes;

    if (fp == NULL) {
        return -1;
    }
    (void)memset(hdr, 0, sizeof hdr);
    (void)memcpy(hdr, "AICW", 4u);
    put_u32(hdr + 4, 1u);      /* version */
    put_u32(hdr + 8, 1u);      /* count */
    (void)memcpy(hdr + 16, name, strlen(name) < 31u ? strlen(name) : 31u);
    put_u32(hdr + 16 + 32, 0u);  /* dtype = f32 */
    put_u32(hdr + 16 + 36, 2u);  /* ndim = 2 */
    put_u32(hdr + 16 + 40, (uint32_t)dim0);
    put_u32(hdr + 16 + 44, (uint32_t)dim1);
    put_u64(hdr + 16 + 56, 0u);  /* offset = 0 */
    put_u64(hdr + 16 + 64, (uint64_t)bytes);

    if (fwrite(hdr, 1u, sizeof hdr, fp) != sizeof hdr) {
        (void)fclose(fp);
        return -1;
    }
    written = sizeof hdr;
    while (written < payload_off) {
        if (fputc(0, fp) == EOF) {
            (void)fclose(fp);
            return -1;
        }
        written++;
    }
    (void)memset(zero, 0, sizeof zero);
    while (left > 0u) {
        size_t chunk = (left > sizeof zero) ? sizeof zero : left;
        if (fwrite(zero, 1u, chunk, fp) != chunk) {
            (void)fclose(fp);
            return -1;
        }
        left -= chunk;
    }
    (void)fclose(fp);
    return (long)(payload_off + bytes);
}

int main(void)
{
    aicam_arena  a;
    aicam_filemap m;
    aicam_weights w;
    aicam_tensor  t;
    aicam_status  st;
    const char   *tmp = "/tmp/aicam_filemap_test.aicw";
    long          off;

    CHECK_EQ_INT(aicam_arena_init(&a, g_mem, sizeof g_mem), AICAM_OK);

    /* 不存在 / 空路径 / NULL：都要报错，不能返回一个"空映射" */
    CHECK_EQ_INT(aicam_filemap_open("/tmp/definitely-not-here.aicw", &m), AICAM_ERR_IO);
    CHECK_EQ_INT(aicam_filemap_close(&m), AICAM_ERR_STATE);   /* 未打开就关，状态错 */
    CHECK_EQ_INT(aicam_filemap_open(NULL, &m), AICAM_ERR_ARG);

    /* 仓库里的小容器：映射后加载，竞技场只放索引 */
    st = aicam_filemap_open("test/data/tower_small.aicw", &m);
    CHECK_EQ_INT(st, AICAM_OK);
    CHECK(m.len == 4208u);
    CHECK_EQ_INT(aicam_weights_load(&a, m.base, m.len, &w), AICAM_OK);
    CHECK_EQ_INT(aicam_weights_count(&w), 33);
    /* 33 条 × 72 字节 + 少量头部 = 不到 3KB；整份容器 4208 字节没有进竞技场 */
    CHECK(aicam_arena_used(&a) < 3072u);

    {
        int  dim[2];
        dim[0] = 4;
        dim[1] = 12;   /* tower_small 的 patch.weight 是 [d=4][3*P*P=12]，P=2 */
        CHECK_EQ_INT(aicam_weights_bind(&w, "patch.weight", AICAM_DT_F32, 2, dim, &t), AICAM_OK);
        /* 零拷贝：张量数据必须落在映射区里，而不是竞技场里 */
        CHECK((const uint8_t *)t.data >= m.base);
        CHECK((const uint8_t *)t.data < m.base + m.len);
    }
    CHECK_EQ_INT(aicam_filemap_close(&m), AICAM_OK);
    CHECK_EQ_INT(aicam_filemap_close(&m), AICAM_ERR_STATE);

    /* 空文件：没有页可映射 */
    {
        FILE *fp = fopen(tmp, "wb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_filemap_open(tmp, &m), AICAM_ERR_FORMAT);
    }

    /* 截断的容器：只有 header，count 却写着 1 —— 加载阶段就要拦住 */
    {
        FILE *fp = fopen(tmp, "wb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            uint8_t hdr[16];
            (void)memset(hdr, 0, sizeof hdr);
            hdr[0] = 'A'; hdr[1] = 'I'; hdr[2] = 'C'; hdr[3] = 'W';
            hdr[4] = 1;
            hdr[8] = 1;
            (void)fwrite(hdr, 1u, sizeof hdr, fp);
            (void)fclose(fp);
        }
        CHECK_EQ_INT(aicam_filemap_open(tmp, &m), AICAM_OK);
        CHECK_EQ_INT(aicam_weights_load(&a, m.base, m.len, &w), AICAM_ERR_FORMAT);
        CHECK_EQ_INT(aicam_filemap_close(&m), AICAM_OK);
    }

    /* 16MB 的权重：如果走"整文件读进竞技场"，2MB 的竞技场会立刻 NOMEM；
     * 映射之后竞技场占用仍然只有索引那么大，而且两份加载给出同一个校验和 */
    {
        size_t bytes = 16u * 1024u * 1024u;
        uint64_t h1;
        uint64_t h2;
        int      dim[2];

        off = make_container(tmp, "big", 1024, 4096, bytes);
        CHECK(off >= 0);

        CHECK_EQ_INT(aicam_arena_init(&a, g_mem, sizeof g_mem), AICAM_OK);
        CHECK_EQ_INT(aicam_filemap_open(tmp, &m), AICAM_OK);
        CHECK(m.len >= bytes);
        CHECK_EQ_INT(aicam_weights_load(&a, m.base, m.len, &w), AICAM_OK);
        CHECK(aicam_arena_used(&a) < 1024u);   /* 一条索引 + 对齐，不随文件大小增长 */

        dim[0] = 1024;
        dim[1] = 4096;
        CHECK_EQ_INT(aicam_weights_bind(&w, "big", AICAM_DT_F32, 2, dim, &t), AICAM_OK);
        CHECK_EQ_INT(t.count, bytes / sizeof(float));
        h1 = aicam_tensor_checksum(&t);

        /* 再绑一次同一块：同一份映射必须给出同一个数（没有隐藏的可变状态） */
        CHECK_EQ_INT(aicam_weights_bind(&w, "big", AICAM_DT_F32, 2, dim, &t), AICAM_OK);
        h2 = aicam_tensor_checksum(&t);
        CHECK(h1 == h2);

        CHECK_EQ_INT(aicam_filemap_close(&m), AICAM_OK);
    }
    (void)remove(tmp);

    CHECK_SUMMARY("test_filemap");
}
