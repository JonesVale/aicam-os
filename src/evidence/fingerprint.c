/* evidence/fingerprint.c —— B-05 权重指纹（SHA-256 全文） */
#include "evidence/fingerprint.h"

#include <stdio.h>
#include <string.h>

#include "evidence/sha256.h"

void aicam_fp_hex(const void *data, size_t len, char out[AICAM_FP_HEX_BUF])
{
    uint8_t dig[32];

    if (out == NULL) {
        return;
    }
    aicam_sha256(data, len, dig);
    for (int i = 0; i < 32; i++) {
        (void)snprintf(out + (size_t)i * 2u, 3u, "%02x", dig[i]);
    }
    out[AICAM_FP_HEX_CHARS] = '\0';
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

int aicam_fp_match(const char *text, size_t text_len, const void *data, size_t len)
{
    uint8_t dig[32];
    size_t  i;

    if (text == NULL) {
        return 0;
    }
    if (text_len < AICAM_FP_HEX_CHARS) {
        return 0;
    }
    aicam_sha256(data, len, dig);
    for (i = 0u; i < AICAM_FP_HEX_CHARS; i++) {
        int want = (i % 2u == 0u) ? (dig[i / 2u] >> 4) : (dig[i / 2u] & 0x0fu);
        if (hex_nibble(text[i]) != want) {
            return 0;
        }
    }
    /* 尾部只允许空白或 NUL：出现别的字符说明这不是"一个指纹"，不接受 */
    for (i = AICAM_FP_HEX_CHARS; i < text_len; i++) {
        char c = text[i];
        if (c == '\0' || c == '\n' || c == '\r' || c == ' ' || c == '\t') {
            break;
        }
        return 0;
    }
    return 1;
}
