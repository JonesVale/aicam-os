/* test/unit/test_fingerprint.c —— B-05 权重指纹：十六进制输出与全文比对
 *
 * 这一项的失败方式很隐蔽：如果比对用了前缀比较，"两份不同权重"会被判成同一份，
 * 于是所有复现都"通过"了。所以这里必须钉住三件事：
 *   ① 输出与已公布向量逐字符相同；
 *   ② 差 1 位、差 1 个字节都必须判否；
 *   ③ 长度不足 64、尾部带杂物都必须判否（不能"读到 64 个就认"）。
 */
#include <stdio.h>
#include <string.h>

#include "evidence/fingerprint.h"
#include "harness.h"

int main(void)
{
    char out[AICAM_FP_HEX_BUF];
    char buf[80];
    char text[96];

    /* "abc" 的 SHA-256：ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad */
    aicam_fp_hex("abc", 3u, out);
    CHECK(strcmp(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    CHECK(strlen(out) == 64u);

    /* 空输入也必须给一个确定的指纹，不能返回空串 */
    aicam_fp_hex("", 0u, out);
    CHECK(strcmp(out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    /* 文本形式（64 hex + 换行）与原始字节比对一致 */
    aicam_fp_hex("aicam", 5u, out);
    (void)snprintf(text, sizeof text, "%s\n", out);
    CHECK_EQ_INT(aicam_fp_match(text, strlen(text), "aicam", 5u), 1);

    /* 差一个字节：必须判否 */
    CHECK_EQ_INT(aicam_fp_match(text, strlen(text), "aicb", 5u), 0);
    /* 差一位十六进制：必须判否（这条专门打"前缀比较"） */
    /* 这里必须拷 sizeof out（65 = 64 hex + NUL）：拷 sizeof buf 会读越界 15 字节，
     * 编译器 -Warray-bounds 已经点出来了 */
    (void)memcpy(buf, out, sizeof out);
    buf[63] = (buf[63] == '0') ? '1' : '0';
    (void)snprintf(text, sizeof text, "%s", buf);
    CHECK_EQ_INT(aicam_fp_match(text, strlen(text), "aicam", 5u), 0);

    /* 长度不足 64：不认 */
    (void)snprintf(text, sizeof text, "%.32s", buf);
    CHECK_EQ_INT(aicam_fp_match(text, strlen(text), "aicam", 5u), 0);

    /* 尾部带一个非空白字符：不认（说明这不是一整个指纹） */
    (void)snprintf(text, sizeof text, "%sX", buf);
    CHECK_EQ_INT(aicam_fp_match(text, strlen(text), "aicam", 5u), 0);

    /* 大写十六进制按同一份比 */
    {
        int i;
        (void)snprintf(text, sizeof text, "%s", out);
        for (i = 0; i < 64; i++) {
            if (text[i] >= 'a' && text[i] <= 'f') {
                text[i] = (char)(text[i] - 'a' + 'A');
            }
        }
        CHECK_EQ_INT(aicam_fp_match(text, 64u, "aicam", 5u), 1);
    }

    CHECK_EQ_INT(aicam_fp_match(NULL, 64u, "aicam", 5u), 0);

    CHECK_SUMMARY("test_fingerprint");
}
