/* host/packs.c — B-08 证据包的写入侧策略 */
#include "host/packs.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AICAM_PACK_SUFFIX ".evp"

static int is_pack_name(const char *name)
{
    size_t n = strlen(name);
    size_t s = strlen(AICAM_PACK_SUFFIX);

    if (n <= s) {
        return 0;
    }
    return strcmp(name + n - s, AICAM_PACK_SUFFIX) == 0;
}

aicam_status aicam_pack_dir_bytes(const char *dir, int *count, long long *bytes)
{
    DIR           *d;
    struct dirent *de;
    struct stat    st;
    long long      total = 0;
    int            n = 0;

    if (count != NULL) {
        *count = 0;
    }
    if (bytes != NULL) {
        *bytes = 0;
    }
    if (dir == NULL) {
        return AICAM_ERR_ARG;
    }
    d = opendir(dir);
    if (d == NULL) {
        return AICAM_ERR_STATE;
    }
    while ((de = readdir(d)) != NULL) {
        char path[AICAM_PACK_PATH_CAP];

        if (!is_pack_name(de->d_name)) {
            continue;
        }
        if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, de->d_name) >= sizeof path) {
            continue;   /* 目录名 + 文件名超长：这份包本来就不是我们写的，不计入 */
        }
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        n++;
        total += (long long)st.st_size;
    }
    (void)closedir(d);
    if (count != NULL) {
        *count = n;
    }
    if (bytes != NULL) {
        *bytes = total;
    }
    return AICAM_OK;
}

/* 找最旧的一份：mtime 最小，同秒时文件名小的优先。
 * 只删我们自己的 .evp，别的后缀一律不碰。 */
static aicam_status oldest_pack(const char *dir, char *name_out, size_t cap)
{
    DIR           *d;
    struct dirent *de;
    struct stat    st;
    long long      best_t = 0;
    int            have = 0;
    char           best[AICAM_PACK_PATH_CAP];

    d = opendir(dir);
    if (d == NULL) {
        return AICAM_ERR_STATE;
    }
    best[0] = '\0';
    while ((de = readdir(d)) != NULL) {
        char path[AICAM_PACK_PATH_CAP];

        if (!is_pack_name(de->d_name)) {
            continue;
        }
        if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, de->d_name) >= sizeof path) {
            continue;
        }
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (!have || (long long)st.st_mtime < best_t
            || ((long long)st.st_mtime == best_t && strcmp(de->d_name, best) < 0)) {
            best_t = (long long)st.st_mtime;
            (void)snprintf(best, sizeof best, "%s", de->d_name);
            have = 1;
        }
    }
    (void)closedir(d);
    if (!have) {
        return AICAM_ERR_STATE;
    }
    if (strlen(best) + 1u > cap) {
        return AICAM_ERR_NOMEM;
    }
    (void)memcpy(name_out, best, strlen(best) + 1u);
    return AICAM_OK;
}

/* 删到"份数 ≤ keep 且字节 ≤ max_bytes"为止；keep=0 且 max_bytes=0 表示什么都不做。
 * keep 用的是"目标份数"而不是 policy 字段，因为写之前要留名额（见 packs.h）。 */
static aicam_status rotate_to(const char *dir, int keep, long long max_bytes, int *removed)
{
    int removed_n = 0;

    if (removed != NULL) {
        *removed = 0;
    }
    if (dir == NULL) {
        return AICAM_ERR_ARG;
    }
    if (keep <= 0 && max_bytes <= 0) {
        return AICAM_OK;   /* 策略没开：一个文件都不碰 */
    }
    for (;;) {
        int       count = 0;
        long long bytes = 0;
        char      name[AICAM_PACK_PATH_CAP];
        char      path[AICAM_PACK_PATH_CAP];
        aicam_status st = aicam_pack_dir_bytes(dir, &count, &bytes);

        if (st != AICAM_OK) {
            if (removed != NULL) {
                *removed = removed_n;
            }
            return st;
        }
        /* 两个条件任一超限都要继续删：先删最旧，删到同时满足 */
        if ((keep > 0 && count > keep) || (max_bytes > 0 && bytes > max_bytes)) {
            st = oldest_pack(dir, name, sizeof name);
            if (st != AICAM_OK) {
                if (removed != NULL) {
                    *removed = removed_n;
                }
                return st;   /* 目录里还有包却挑不出来：不再盲删 */
            }
            if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path) {
                if (removed != NULL) {
                    *removed = removed_n;
                }
                return AICAM_ERR_NOMEM;
            }
            if (unlink(path) != 0) {
                if (removed != NULL) {
                    *removed = removed_n;
                }
                return AICAM_ERR_STATE;
            }
            removed_n++;
            continue;
        }
        break;
    }
    if (removed != NULL) {
        *removed = removed_n;
    }
    return AICAM_OK;
}

aicam_status aicam_pack_rotate(const char *dir, const aicam_pack_policy *p, int *removed)
{
    if (removed != NULL) {
        *removed = 0;
    }
    if (dir == NULL || p == NULL) {
        return AICAM_ERR_ARG;
    }
    return rotate_to(dir, p->keep_max, p->max_bytes, removed);
}

aicam_status aicam_pack_make_room(const char *dir, const aicam_pack_policy *p, int slots,
                                 int *removed)
{
    int keep;
    int removed_n = 0;
    aicam_status st;

    if (removed != NULL) {
        *removed = 0;
    }
    if (dir == NULL || p == NULL) {
        return AICAM_ERR_ARG;
    }
    if (p->keep_max <= 0) {
        /* 只给了字节上限：份数不管，交给写失败后的 rotate 兜底 */
        return rotate_to(dir, 0, p->max_bytes, removed);
    }
    if (slots < 0) {
        slots = 0;
    }
    keep = p->keep_max - slots;
    if (keep > 0) {
        return rotate_to(dir, keep, p->max_bytes, removed);
    }
    /* slots ≥ keep_max：写之前必须把 *.evp 清空（rotate_to 的 keep=0 表示"不按条数"，
     * 所以这里不能把 0 传下去，得自己删到底）。 */
    st = rotate_to(dir, 0, p->max_bytes, &removed_n);
    while (st == AICAM_OK) {
        int       n = 0;
        long long b = 0;
        char      name[AICAM_PACK_PATH_CAP];
        char      path[AICAM_PACK_PATH_CAP];

        st = aicam_pack_dir_bytes(dir, &n, &b);
        if (st != AICAM_OK || n == 0) {
            break;
        }
        st = oldest_pack(dir, name, sizeof name);
        if (st != AICAM_OK) {
            break;
        }
        if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path) {
            st = AICAM_ERR_NOMEM;
            break;
        }
        if (unlink(path) != 0) {
            st = AICAM_ERR_STATE;
            break;
        }
        removed_n++;
    }
    if (removed != NULL) {
        *removed = removed_n;
    }
    return st;
}
