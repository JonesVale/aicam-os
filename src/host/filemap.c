/* host/filemap.c —— 只读文件映射 */
#include "host/filemap.h"

#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

aicam_status aicam_filemap_open(const char *path, aicam_filemap *m)
{
    struct stat sb;
    int         fd;
    void       *p;

    if (path == NULL || m == NULL) {
        return AICAM_ERR_ARG;
    }
    (void)memset(m, 0, sizeof *m);

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return AICAM_ERR_IO;
    }
    if (fstat(fd, &sb) != 0) {
        (void)close(fd);
        return AICAM_ERR_IO;
    }
    if (sb.st_size <= 0) {
        (void)close(fd);
        return AICAM_ERR_FORMAT;   /* 空文件没有页可映射，报格式而不是"空指针" */
    }
    p = mmap(NULL, (size_t)sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    (void)close(fd);               /* 映射建立后 fd 可关，页仍然有效 */
    if (p == MAP_FAILED) {
        return AICAM_ERR_IO;
    }
    /* 顺序访问一次的性质提示：页缓存按需填充，不预读整个文件 */
    (void)madvise(p, (size_t)sb.st_size, MADV_SEQUENTIAL);

    m->base = (const uint8_t *)p;
    m->len = (size_t)sb.st_size;
    m->open = 1;
    return AICAM_OK;
}

aicam_status aicam_filemap_close(aicam_filemap *m)
{
    if (m == NULL || !m->open) {
        return AICAM_ERR_STATE;
    }
    if (munmap((void *)m->base, m->len) != 0) {
        return AICAM_ERR_IO;
    }
    m->base = NULL;
    m->len = 0u;
    m->open = 0;
    return AICAM_OK;
}
