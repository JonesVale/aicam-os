#include "host/rss.h"

#include <stdio.h>
#include <unistd.h>

long aicam_rss_kb(void)
{
    long           pagesize = 0;
    long           pages = 0;
    long           total = 0;
    char           line[256];
    FILE          *f;

    /* 用 fscanf 直读而不是先 fseek/stat：statm 是轻量的实时快照，不必整份读 */
    f = fopen("/proc/self/statm", "r");
    if (f == NULL) {
        return -1;
    }
    if (fgets(line, (int)sizeof line, f) == NULL) {
        (void)fclose(f);
        return -1;
    }
    (void)fclose(f);

    /* statm 第一列是虚拟大小、第二列才是驻留页数；只取前两列，其余不要 */
    if (sscanf(line, "%ld %ld", &total, &pages) != 2 || pages <= 0) {
        return -1;
    }
    (void)total;   /* 虚拟大小与"内存增长"无关，收下只是为了把格式对齐 */
    pagesize = sysconf(_SC_PAGESIZE);
    if (pagesize <= 0) {
        return -1;
    }
    return pages * pagesize / 1024;
}
