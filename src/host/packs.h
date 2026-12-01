/* host/packs.h — B-08 证据包的写入侧策略
 *
 * 1000 帧的批跑上几天，包目录一定会满。这里只做两件事：算目录占用、按“最旧优先”
 * 删自己的包。删文件是不可逆动作，所以策略**默认关闭**，必须显式给参数才生效；
 * 而且只删 *.evp，绝不碰目录里其他文件（客户的帧归档往往就在同一个盘上）。
 */
#ifndef AICAM_HOST_PACKS_H
#define AICAM_HOST_PACKS_H

#include "common/base.h"
#include "common/err.h"

#define AICAM_PACK_PATH_CAP 512

typedef struct {
    int       keep_max;    /* 最多保留几份；<=0 表示不按条数限制 */
    long long max_bytes;   /* 目录里 .evp 总字节上限；<=0 表示不按字节限制 */
} aicam_pack_policy;

/* 统计目录里 *.evp 的份数与总字节。目录打不开返回 ERR_STATE，count/bytes 置 0。 */
aicam_status aicam_pack_dir_bytes(const char *dir, int *count, long long *bytes);

/* 按策略删到满足为止：先按条数、再按字节，每次都删“最旧的一份”（mtime 最小，
 * 同秒时按文件名升序，保证两次运行删的是同一批）。
 * 两个上限都 <=0 时不删任何东西，removed=0。
 * 返回 OK（含“没删”与“删了 N 份”）；目录打不开、删除失败返回对应错误，removed
 * 写已成功删除的份数，便于调用方如实上报。 */
aicam_status aicam_pack_rotate(const char *dir, const aicam_pack_policy *p, int *removed);

/* 写新包之前腾地方：调用后目录里留出 slots 个名额（即份数 ≤ keep_max - slots）。
 * 与 rotate 分开是因为两者的后置条件不同：
 *   rotate    —— 调用完目录"已经"满足上限（用于事后 prune 与写失败后的兜底）；
 *   make_room —— 调用完"还差"几份就满足上限（用于写之前，否则每写一份就多一份，
 *                上限永远差 1：keep=1 时目录里会留下 2 份，这正是回归里抓到的那条）。
 * 只看份数不看字节：字节上限由写失败后的 rotate 兜底，事先不可能知道下一份多大。 */
aicam_status aicam_pack_make_room(const char *dir, const aicam_pack_policy *p, int slots,
                                 int *removed);

#endif /* AICAM_HOST_PACKS_H */
