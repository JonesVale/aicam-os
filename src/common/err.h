/* common/err.h —— 统一错误码
 * 判定路径里不抛异常、不返回 errno，一律返回负值错误码，由调用方逐层向上传递并在证据里记录。
 */
#ifndef AICAM_ERR_H
#define AICAM_ERR_H

typedef enum {
    AICAM_OK = 0,
    AICAM_ERR_ARG = -1,        /* 入参非法 */
    AICAM_ERR_NOMEM = -2,      /* 预算不足，不允许回退到动态分配 */
    AICAM_ERR_IO = -3,         /* 读取或写入失败 */
    AICAM_ERR_FORMAT = -4,     /* 输入格式不符（JPEG 结构、证据包结构） */
    AICAM_ERR_UNSUPPORTED = -5,/* 平台或指令集不支持 */
    AICAM_ERR_NUMERIC = -6,    /* 数值超出容差或出现非有限值 */
    AICAM_ERR_STATE = -7,      /* 调用顺序错误 */
    AICAM_ERR_INTERNAL = -8    /* 不应发生的内部不一致 */
} aicam_status;

const char *aicam_status_str(aicam_status s);

#endif /* AICAM_ERR_H */
