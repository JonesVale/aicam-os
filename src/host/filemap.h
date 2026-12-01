/* host/filemap.h —— 只读文件映射（权重不进竞技场）
 *
 * 为什么需要它：0.6B 主干的容器是几百 MB，而客户机的内存基线是 4GB，
 * 竞技场预算 1.9GB。要是加载时把整个容器读进内存，光是"读进来"就吃掉一大块，
 * 而且同一份权重会在页缓存和竞技场里各存一遍。
 *
 * 映射之后：容器里的 f32 张量直接指向文件页，bind 出来就是只读视图，零拷贝；
 * 只有 f16 需要展开成 f32 时才真正占竞技场。竞技场里只留索引（每条 72 字节）。
 *
 * 语义边界：映射是只读的、私有的（MAP_PRIVATE + PROT_READ），
 * 文件在映射期间被替换或截断属于调用方的责任，这里不做热更新检测。
 */
#ifndef AICAM_HOST_FILEMAP_H
#define AICAM_HOST_FILEMAP_H

#include "common/base.h"
#include "common/err.h"

typedef struct {
    const uint8_t *base;
    size_t         len;
    int            open;
} aicam_filemap;

/* 打开并映射。文件不存在/无权限报 ERR_IO；空文件报 ERR_FORMAT（没有可映射的页）。 */
aicam_status aicam_filemap_open(const char *path, aicam_filemap *m);

/* 解除映射。重复关闭报 ERR_STATE——这不是可以静默忽略的操作。 */
aicam_status aicam_filemap_close(aicam_filemap *m);

#endif /* AICAM_HOST_FILEMAP_H */
