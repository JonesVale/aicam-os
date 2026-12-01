/* test/unit/test_reader.c —— A-03 验收测试
 *
 * 验三件事：①文件读取不截断、容量不足明确报错；②目录只收 jpg/jpeg 且顺序
 * 稳定（同一目录两次打开给出同一序列）；③目录遍历过程中零动态分配，
 * 这是"运行期零分配"在取帧路径上的第一个落点。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "host/arena.h"
#include "ingest/reader.h"
#include "harness.h"

/* wrap_alloc.c 提供的观测点 */
int aicam_test_alloc_calls(void);

static unsigned char g_mem[1u * 1024u * 1024u];

static int write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "wb");
    size_t n = strlen(content);
    if (f == NULL) {
        return -1;
    }
    if (fwrite(content, 1u, n, f) != n) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

int main(void)
{
    aicam_arena arena;
    char        dir[256];
    char        path[512];
    char        sub[64];
    uint8_t    *buf = NULL;
    size_t      len = 0;
    aicam_dir_reader r;
    const char *name;
    const char *expect[4];
    int         idx;
    int         alloc_before;

    CHECK_EQ_INT(aicam_arena_init(&arena, g_mem, sizeof g_mem), AICAM_OK);

    (void)snprintf(sub, sizeof sub, "aicam_rd_XXXXXX");
    CHECK(mkdtemp(sub) != NULL);
    (void)snprintf(dir, sizeof dir, "./%s", sub);

    (void)snprintf(path, sizeof path, "%s/a.jpg", dir);
    CHECK_EQ_INT(write_file(path, "AAAA"), 0);
    (void)snprintf(path, sizeof path, "%s/b.JPG", dir);
    CHECK_EQ_INT(write_file(path, "BBBBBB"), 0);
    (void)snprintf(path, sizeof path, "%s/C.jpeg", dir);
    CHECK_EQ_INT(write_file(path, "CCCCCCCC"), 0);
    (void)snprintf(path, sizeof path, "%s/d.Jpg", dir);
    CHECK_EQ_INT(write_file(path, "DD"), 0);
    (void)snprintf(path, sizeof path, "%s/skip.txt", dir);
    CHECK_EQ_INT(write_file(path, "ignore"), 0);
    (void)snprintf(path, sizeof path, "%s/skip.png", dir);
    CHECK_EQ_INT(write_file(path, "ignore"), 0);

    /* ① 读文件：长度正确、内容正确 */
    (void)snprintf(path, sizeof path, "%s/C.jpeg", dir);
    CHECK_EQ_INT(aicam_read_file(path, NULL, 0u, &len), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_read_file(path, NULL, 16u, NULL), AICAM_ERR_ARG);
    {
        uint8_t small[4];
        CHECK_EQ_INT(aicam_read_file(path, small, sizeof small, &len), AICAM_ERR_NOMEM);
        CHECK_EQ_INT(len, 0); /* 报错时不得留下半截长度，避免上游误用 */
    }
    CHECK_EQ_INT(aicam_read_file_arena(&arena, path, &buf, &len), AICAM_OK);
    CHECK_EQ_INT(len, 8);
    CHECK(buf != NULL && memcmp(buf, "CCCCCCCC", 8u) == 0);

    /* 不存在的路径必须是 IO 错，而不是解出零长度 */
    CHECK_EQ_INT(aicam_read_file_arena(&arena, "no/such/file.jpg", &buf, &len), AICAM_ERR_IO);

    /* ② 目录：过滤 + 顺序 */
    CHECK_EQ_INT(aicam_dir_open(&r, &arena, dir), AICAM_OK);
    CHECK_EQ_INT(aicam_dir_count(&r), 4);
    expect[0] = "C.jpeg";
    expect[1] = "a.jpg";
    expect[2] = "b.JPG";
    expect[3] = "d.Jpg";
    for (idx = 0; idx < 4; idx++) {
        name = aicam_dir_next(&r);
        CHECK(name != NULL);
        if (name != NULL) {
            CHECK(strcmp(name, expect[idx]) == 0);
        }
    }
    CHECK(aicam_dir_next(&r) == NULL);

    /* ②b 换后缀扫描（校验一批证据包用）：只收 .evp、排序口径同一套，
     * 后缀不写点必须报 ARG——"evp" 会静默收不到文件，比报错难查 */
    {
        (void)snprintf(path, sizeof path, "%s/x.evp", dir);
        CHECK_EQ_INT(write_file(path, "XX"), 0);
        (void)snprintf(path, sizeof path, "%s/y.EVP", dir);
        CHECK_EQ_INT(write_file(path, "YY"), 0);
        CHECK_EQ_INT(aicam_dir_open_ext(&r, &arena, dir, ".evp"), AICAM_OK);
        CHECK_EQ_INT(aicam_dir_count(&r), 2);
        name = aicam_dir_next(&r);
        CHECK(name != NULL && strcmp(name, "x.evp") == 0);
        name = aicam_dir_next(&r);
        CHECK(name != NULL && strcmp(name, "y.EVP") == 0);
        CHECK_EQ_INT(aicam_dir_open_ext(&r, &arena, dir, "evp"), AICAM_ERR_ARG);
    }

    /* ③ 遍历段零动态分配 */
    CHECK_EQ_INT(aicam_dir_open(&r, &arena, dir), AICAM_OK);
    alloc_before = aicam_test_alloc_calls();
    while (aicam_dir_next(&r) != NULL) {
        /* 空转，只为计数 */
    }
    CHECK_EQ_INT(aicam_test_alloc_calls(), alloc_before);

    (void)snprintf(path, sizeof path, "%s/a.jpg", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/b.JPG", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/C.jpeg", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/d.Jpg", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/skip.txt", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/skip.png", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/x.evp", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof path, "%s/y.EVP", dir);
    (void)unlink(path);
    (void)rmdir(dir);

    CHECK_SUMMARY("test_reader");
}
