/* test/unit/test_packs.c —— B-08 滚动策略：只删自己的 .evp，按最旧优先
 *
 * 删文件是不可逆的，所以这里钉住四条：
 *   ① 两个上限都不给时一个文件都不删；
 *   ② 按条数删时删最旧的（mtime 最小者优先，同秒按名字）；
 *   ③ 只删 *.evp，目录里的别的东西（客户的帧归档、说明文件）一律不动；
 *   ④ 目录不存在返回 ERR_STATE，而不是"当作 0 份"静默通过。
 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <utime.h>

#include "host/packs.h"
#include "harness.h"

static void make_file(const char *dir, const char *name, size_t bytes, long mtime)
{
    char           path[512];
    FILE          *fp;
    struct utimbuf ut;

    (void)snprintf(path, sizeof path, "%s/%s", dir, name);
    fp = fopen(path, "wb");
    if (fp == NULL) {
        return;
    }
    for (size_t i = 0; i < bytes; i++) {
        (void)fputc('x', fp);
    }
    (void)fclose(fp);
    ut.actime = mtime;
    ut.modtime = mtime;
    (void)utime(path, &ut);
}

static int exists(const char *dir, const char *name)
{
    char        path[512];
    struct stat st;

    (void)snprintf(path, sizeof path, "%s/%s", dir, name);
    return (stat(path, &st) == 0) ? 1 : 0;
}

int main(void)
{
    char              tmpl[] = "/tmp/aicam_packs_XXXXXX";
    char             *dir;
    aicam_pack_policy pol;
    int               removed = -1;
    int               count = -1;
    long long         bytes = -1;

    dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (dir == NULL) {
        CHECK_SUMMARY("test_packs");
    }
    make_file(dir, "p0.evp", 100u, 1000);
    make_file(dir, "p1.evp", 100u, 1001);
    make_file(dir, "p2.evp", 100u, 1002);
    make_file(dir, "p3.evp", 100u, 1003);
    make_file(dir, "p4.evp", 100u, 1004);
    make_file(dir, "p5.evp", 100u, 1005);
    make_file(dir, "note.txt", 50u, 900);   /* 不是包：任何策略都不该动它 */

    CHECK_EQ_INT(aicam_pack_dir_bytes(dir, &count, &bytes), AICAM_OK);
    CHECK_EQ_INT(count, 6);
    CHECK_EQ_INT(bytes, 600);

    /* ① 没给上限：一个都不删 */
    pol.keep_max = 0;
    pol.max_bytes = 0;
    CHECK_EQ_INT(aicam_pack_rotate(dir, &pol, &removed), AICAM_OK);
    CHECK_EQ_INT(removed, 0);
    CHECK_EQ_INT(aicam_pack_dir_bytes(dir, &count, &bytes), AICAM_OK);
    CHECK_EQ_INT(count, 6);

    /* ② 按条数删：留 3 份，删掉最旧的 p0/p1/p2 */
    pol.keep_max = 3;
    CHECK_EQ_INT(aicam_pack_rotate(dir, &pol, &removed), AICAM_OK);
    CHECK_EQ_INT(removed, 3);
    CHECK_EQ_INT(exists(dir, "p0.evp"), 0);
    CHECK_EQ_INT(exists(dir, "p1.evp"), 0);
    CHECK_EQ_INT(exists(dir, "p2.evp"), 0);
    CHECK_EQ_INT(exists(dir, "p3.evp"), 1);
    CHECK_EQ_INT(exists(dir, "p4.evp"), 1);
    CHECK_EQ_INT(exists(dir, "p5.evp"), 1);
    /* ③ 非 .evp 不动 */
    CHECK_EQ_INT(exists(dir, "note.txt"), 1);

    /* 再按字节删：剩 300 字节，上限 250 字节 → 再删掉最旧的一份 */
    pol.keep_max = 0;
    pol.max_bytes = 250;
    CHECK_EQ_INT(aicam_pack_rotate(dir, &pol, &removed), AICAM_OK);
    CHECK_EQ_INT(removed, 1);
    CHECK_EQ_INT(exists(dir, "p3.evp"), 0);
    CHECK_EQ_INT(exists(dir, "p4.evp"), 1);
    CHECK_EQ_INT(aicam_pack_dir_bytes(dir, &count, &bytes), AICAM_OK);
    CHECK_EQ_INT(count, 2);
    CHECK_EQ_INT(bytes, 200);

    /* 目录不存在：ERR_STATE，不能静默当 0 份 */
    pol.keep_max = 1;
    CHECK_EQ_INT(aicam_pack_rotate("/tmp/aicam_no_such_dir_zz", &pol, &removed), AICAM_ERR_STATE);
    CHECK_EQ_INT(aicam_pack_dir_bytes("/tmp/aicam_no_such_dir_zz", &count, &bytes),
                 AICAM_ERR_STATE);
    CHECK_EQ_INT(count, 0);

    /* 参数检查 */
    CHECK_EQ_INT(aicam_pack_rotate(dir, NULL, &removed), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_pack_rotate(NULL, &pol, &removed), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_pack_make_room(dir, NULL, 1, &removed), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_pack_make_room(NULL, &pol, 1, &removed), AICAM_ERR_ARG);

    /* ⑤ 写入前腾名额：make_room 的后置条件是"还差 slots 份才到上限"。
     * keep=2、slots=1 时，目录里只能剩 1 份（再写一份才刚好 2 份）。
     * 若把它当成 rotate（后置条件已经是 ≤keep），每写一份就多一份：keep=1 时
     * 目录里会永久留下 2 份，这正是 5l 回归抓到的那条。 */
    {
        char              d2tmpl[] = "/tmp/aicam_packs2_XXXXXX";
        char             *d2 = mkdtemp(d2tmpl);

        CHECK(d2 != NULL);
        if (d2 != NULL) {
            make_file(d2, "q0.evp", 10u, 2000);
            make_file(d2, "q1.evp", 10u, 2001);
            make_file(d2, "q2.evp", 10u, 2002);
            make_file(d2, "keep.txt", 10u, 1999);
            pol.keep_max = 2;
            pol.max_bytes = 0;
            CHECK_EQ_INT(aicam_pack_make_room(d2, &pol, 1, &removed), AICAM_OK);
            CHECK_EQ_INT(removed, 2);
            CHECK_EQ_INT(aicam_pack_dir_bytes(d2, &count, &bytes), AICAM_OK);
            CHECK_EQ_INT(count, 1);
            CHECK_EQ_INT(exists(d2, "q2.evp"), 1);
            CHECK_EQ_INT(exists(d2, "q0.evp"), 0);
            CHECK_EQ_INT(exists(d2, "keep.txt"), 1);

            /* keep=1 且 slots=1：写之前必须清空，否则永远差一份 */
            pol.keep_max = 1;
            CHECK_EQ_INT(aicam_pack_make_room(d2, &pol, 1, &removed), AICAM_OK);
            CHECK_EQ_INT(removed, 1);
            CHECK_EQ_INT(aicam_pack_dir_bytes(d2, &count, &bytes), AICAM_OK);
            CHECK_EQ_INT(count, 0);
            CHECK_EQ_INT(exists(d2, "keep.txt"), 1);

            /* 只给字节上限时不动份数：目录里没包了就一个也不删 */
            pol.keep_max = 0;
            pol.max_bytes = 4096;
            CHECK_EQ_INT(aicam_pack_make_room(d2, &pol, 1, &removed), AICAM_OK);
            CHECK_EQ_INT(removed, 0);

            {
                char        path[512];
                const char *names[2] = { "q2.evp", "keep.txt" };

                for (int k = 0; k < 2; k++) {
                    (void)snprintf(path, sizeof path, "%s/%s", d2, names[k]);
                    (void)unlink(path);
                }
                (void)rmdir(d2);
            }
        }
    }

    /* 清理：删掉测试自建的目录，别在 /tmp 里积垃圾 */
    {
        char path[512];
        const char *names[3] = { "p4.evp", "p5.evp", "note.txt" };
        for (int i = 0; i < 3; i++) {
            (void)snprintf(path, sizeof path, "%s/%s", dir, names[i]);
            (void)unlink(path);
        }
        (void)rmdir(dir);
    }

    CHECK_SUMMARY("test_packs");
}
