/* evidence/fingerprint.h —— B-05 权重指纹的公共件
 *
 * "换权重即换指纹"这句话要成立，必须有两件事同时做到：
 *   ① 指纹从**权重文件的全部字节**算，不是从几个维度字段算；
 *   ② 比对按**全文**比，不做前缀比较——前缀比较会把两份不同权重判成同一份。
 *
 * 这里只做这两件，不猜"哪个文件算权重"（那是调用方的事）。
 */
#ifndef AICAM_EVIDENCE_FINGERPRINT_H
#define AICAM_EVIDENCE_FINGERPRINT_H

#include "common/base.h"

#define AICAM_FP_HEX_CHARS 64
#define AICAM_FP_HEX_BUF   65   /* 64 个十六进制字符 + 结尾 NUL */

/* 把 data 的 SHA-256 写成 64 个小写十六进制字符（不带换行）。out 至少 65 字节。 */
void aicam_fp_hex(const void *data, size_t len, char out[AICAM_FP_HEX_BUF]);

/* 校验一段文本里的指纹是否等于 data 的 SHA-256。
 * text 允许尾部有换行/空白（包里存的是"64 hex + 换行"，便于人眼复制）。
 * 长度不足 64、字符非十六进制、大小写混写都接受（大小写按同一份比）。
 * 返回 1 一致，0 不一致或文本无效。 */
int aicam_fp_match(const char *text, size_t text_len, const void *data, size_t len);

#endif /* AICAM_EVIDENCE_FINGERPRINT_H */
