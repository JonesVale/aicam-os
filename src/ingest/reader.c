#include "ingest/reader.h"

#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

aicam_status aicam_read_file(const char *path, uint8_t *buf, size_t cap, size_t *out_len)
{
    int     fd;
    ssize_t got;
    size_t  total = 0;

    if (path == NULL || buf == NULL || cap == 0u || out_len == NULL) {
        return AICAM_ERR_ARG;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return AICAM_ERR_IO;
    }
    while (total < cap) {
        got = read(fd, buf + total, cap - total);
        if (got < 0) {
            (void)close(fd);
            return AICAM_ERR_IO;
        }
        if (got == 0) {
            break;
        }
        total += (size_t)got;
    }
    (void)close(fd);

    /* 缓冲区写满而文件还有余量，视为预算不足，不返回半帧 */
    if (total == cap) {
        struct stat st;
        if (stat(path, &st) == 0 && (size_t)st.st_size > total) {
            return AICAM_ERR_NOMEM;
        }
    }
    *out_len = total;
    return AICAM_OK;
}

aicam_status aicam_read_file_arena(aicam_arena *a, const char *path, uint8_t **out, size_t *out_len)
{
    struct stat st;
    uint8_t    *buf;
    aicam_status s;

    if (a == NULL || path == NULL || out == NULL || out_len == NULL) {
        return AICAM_ERR_ARG;
    }
    if (stat(path, &st) != 0) {
        return AICAM_ERR_IO;
    }
    if (st.st_size <= 0) {
        return AICAM_ERR_FORMAT;
    }
    buf = (uint8_t *)aicam_arena_alloc(a, (size_t)st.st_size, 64u);
    if (buf == NULL) {
        return AICAM_ERR_NOMEM;
    }
    s = aicam_read_file(path, buf, (size_t)st.st_size, out_len);
    if (s != AICAM_OK) {
        return s;
    }
    *out = buf;
    return AICAM_OK;
}

/* 后缀匹配。ext 为 NULL 时按取帧的老口径（.jpg/.jpeg）；给了 ext 就只收那一种，
 * 用于"按目录校验一批证据包"这类非取帧场景——不另写一套扫描，免得多出一条
 * 会被悄悄改歪的排序/计数路径。 */
static int name_matches(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');

    if (dot == NULL) {
        return 0;
    }
    if (ext == NULL) {
        return strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0;
    }
    return strcasecmp(dot, ext) == 0;
}

static aicam_status dir_open_impl(aicam_dir_reader *r, aicam_arena *a, const char *dir,
                                  const char *ext)
{
    DIR           *d;
    struct dirent *e;
    char          *names;
    char           scratch[AICAM_NAME_MAX];
    int            n = 0;
    int            i;

    if (r == NULL || a == NULL || dir == NULL) {
        return AICAM_ERR_ARG;
    }
    if (strlen(dir) >= sizeof r->dir) {
        return AICAM_ERR_ARG;
    }
    (void)strcpy(r->dir, dir);

    d = opendir(dir);
    if (d == NULL) {
        return AICAM_ERR_IO;
    }

    /* 第一遍：计数，用于一次性切出名字数组（避免扩容） */
    while ((e = readdir(d)) != NULL) {
        if (name_matches(e->d_name, ext)) {
            n++;
        }
    }
    if (n == 0) {
        (void)closedir(d);
        return AICAM_ERR_FORMAT;
    }
    names = (char *)aicam_arena_alloc(a, (size_t)n * AICAM_NAME_MAX, 64u);
    if (names == NULL) {
        (void)closedir(d);
        return AICAM_ERR_NOMEM;
    }

    /* 第二遍：填名字 */
    (void)closedir(d);
    d = opendir(dir);
    if (d == NULL) {
        return AICAM_ERR_IO;
    }
    n = 0;
    while ((e = readdir(d)) != NULL && n < 100000) {
        if (!name_matches(e->d_name, ext)) {
            continue;
        }
        if (strlen(e->d_name) >= AICAM_NAME_MAX) {
            continue;
        }
        (void)memcpy(names + (size_t)n * AICAM_NAME_MAX, e->d_name, strlen(e->d_name) + 1u);
        n++;
    }
    (void)closedir(d);

    /* 插入排序：稳定，从小样本到两百帧量级都够用，且不引入 qsort 的实现差异 */
    for (i = 1; i < n; i++) {
        int j = i;
        (void)memcpy(scratch, names + (size_t)i * AICAM_NAME_MAX, AICAM_NAME_MAX);
        while (j > 0 && strcmp(names + (size_t)(j - 1) * AICAM_NAME_MAX, scratch) > 0) {
            (void)memcpy(names + (size_t)j * AICAM_NAME_MAX, names + (size_t)(j - 1) * AICAM_NAME_MAX, AICAM_NAME_MAX);
            j--;
        }
        (void)memcpy(names + (size_t)j * AICAM_NAME_MAX, scratch, AICAM_NAME_MAX);
    }

    r->arena = a;
    r->items = (char (*)[AICAM_NAME_MAX])names;
    r->count = n;
    r->cursor = 0;
    return AICAM_OK;
}

aicam_status aicam_dir_open(aicam_dir_reader *r, aicam_arena *a, const char *dir)
{
    return dir_open_impl(r, a, dir, NULL);
}

aicam_status aicam_dir_open_ext(aicam_dir_reader *r, aicam_arena *a, const char *dir,
                                const char *ext)
{
    if (ext == NULL || ext[0] != '.') {
        return AICAM_ERR_ARG;   /* 只收 ".evp" 这种写法，避免传出 "evp" 时静默收不到文件 */
    }
    return dir_open_impl(r, a, dir, ext);
}

const char *aicam_dir_next(aicam_dir_reader *r)
{
    if (r == NULL || r->cursor >= r->count) {
        return NULL;
    }
    return r->items[r->cursor++];
}

int aicam_dir_count(const aicam_dir_reader *r)
{
    return r == NULL ? 0 : r->count;
}
