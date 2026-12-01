/* ingest/reader.h —— 取帧来源
 *
 * 三种来源（文件、目录、MJPEG 流）统一成“拿一帧像素”的接口。当前只实现前两种，
 * 因为 P0 的证明阶段只用历史图，MJPEG 属 D 阶段。
 *
 * 内存纪律：判定路径不允许动态分配，因此读文件由调用方提供缓冲区，
 * 或直接从竞技场切。目录扫描发生在启动阶段（与竞技场切区同属冷启动），
 * 允许 libc 内部的一次性分配；这一点在证据里记为“启动期分配”，不算运行期。
 */
#ifndef AICAM_INGEST_READER_H
#define AICAM_INGEST_READER_H

#include "common/base.h"
#include "common/err.h"
#include "host/arena.h"

#define AICAM_NAME_MAX 192

/* 把整个文件读入调用方缓冲区。cap 不足返回 ERR_NOMEM，不截断、不重试。 */
aicam_status aicam_read_file(const char *path, uint8_t *buf, size_t cap, size_t *out_len);

/* 直接读入竞技场。先探测长度再切，避免估大小。 */
aicam_status aicam_read_file_arena(aicam_arena *a, const char *path, uint8_t **out, size_t *out_len);

/* 目录扫描：只收 .jpg/.jpeg（大小写不敏感），按名字升序，保证回放顺序可复现。 */
typedef struct {
    aicam_arena *arena;
    char         dir[512];
    char       (*items)[AICAM_NAME_MAX];
    int          count;
    int          cursor;
} aicam_dir_reader;

aicam_status aicam_dir_open(aicam_dir_reader *r, aicam_arena *a, const char *dir);
/* 同一套扫描、换后缀（如 ".evp"）：校验一批证据包时用。ext 必须以 '.' 开头，
 * 否则 ERR_ARG——"evp" 这种写法会静默收不到文件，比报错更难查。 */
aicam_status aicam_dir_open_ext(aicam_dir_reader *r, aicam_arena *a, const char *dir,
                                const char *ext);
const char  *aicam_dir_next(aicam_dir_reader *r);   /* 取下一个文件名，NULL 表示结束 */
int          aicam_dir_count(const aicam_dir_reader *r);

#endif /* AICAM_INGEST_READER_H */
