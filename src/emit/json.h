/* emit/json.h —— 判定记录的 JSON 输出（A-10）
 *
 * 输出是"给人看、也给机器读"的一行 JSON：键序固定，数值定点 6 位，64 位指纹以
 * 十六进制字符串出现（JSON 数字超过 2^53 会在解析侧丢精度，指纹一丢精度就没用了）。
 *
 * 字符串一律转义（引号、反斜杠、控制字符）。文件名里出现引号不是攻击，
 * 但它能让整条记录变成半截文本，那才是真问题。
 */
#ifndef AICAM_EMIT_JSON_H
#define AICAM_EMIT_JSON_H

#include "common/base.h"
#include "common/err.h"
#include "judge/verdict.h"

aicam_status aicam_emit_decision(const aicam_decision *d, char *buf, size_t cap);

#endif /* AICAM_EMIT_JSON_H */
