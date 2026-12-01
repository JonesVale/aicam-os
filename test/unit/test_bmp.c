/* test/unit/test_bmp.c —— 未压缩 BMP 解码
 *
 * 样品给的是 8 位灰度 BMP（1216x2160），判定链路原本只认基线 JPEG。
 * 这里用构造出来的最小 BMP 把三条性质钉死：
 *   1) 行序：自下而上（默认）与自上而下（负高度）不能搞反；
 *   2) 行跨度：4 字节对齐的填充不能当像素读；
 *   3) 拒绝：RLE/16 位/截断/多平面一律明确拒绝，绝不“尽量解”。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/arena.h"
#include "image/bmp.h"
#include "image/image.h"
#include "harness.h"

static unsigned char g_arena_mem[8u * 1024u * 1024u];

static void put16(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static void put32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

/* 造一张 BI_RGB BMP：w/h 为逻辑尺寸（h 为负表示自上而下），bpp 为 8/24/32。
 * 像素区由调用方按行填，返回整份字节数。pixels 必须是 stride*h 字节。 */
static size_t build_bmp(unsigned char *buf, size_t cap, int w, int h, int bpp,
                        const unsigned char *pal, size_t pal_n,
                        const unsigned char *pixels, size_t pix_bytes)
{
    size_t off = 14u + 40u + pal_n * 4u;
    size_t stride = ((size_t)w * (size_t)bpp + 31u) / 32u * 4u;
    size_t total = off + stride * (size_t)(h < 0 ? -h : h);
    size_t i;

    memset(buf, 0, cap);
    buf[0] = 'B';
    buf[1] = 'M';
    put32(buf + 2, (unsigned long)total);
    put32(buf + 10, (unsigned long)off);
    put32(buf + 14, 40u);
    put32(buf + 18, (unsigned long)w);
    put32(buf + 22, (unsigned long)((unsigned int)h & 0xFFFFFFFFu));   /* 负高度=自上而下 */
    put16(buf + 26, 1u);
    put16(buf + 28, (unsigned int)bpp);
    put32(buf + 30, 0u);
    if (pal != NULL) {
        for (i = 0; i < pal_n; i++) {
            buf[14u + 40u + i * 4u + 0u] = pal[i * 3u + 2u];
            buf[14u + 40u + i * 4u + 1u] = pal[i * 3u + 1u];
            buf[14u + 40u + i * 4u + 2u] = pal[i * 3u + 0u];
        }
        put32(buf + 46, (unsigned long)pal_n);
    }
    memcpy(buf + off, pixels, pix_bytes);
    return total;
}

static void case_gray8_palette(void)
{
    unsigned char bmp[256];
    unsigned char pal[3 * 3] = { 255, 0, 0,   0, 255, 0,   0, 0, 255 };
    /* 3x2，stride=4（3 字节像素 + 1 字节填充）；自下而上：文件首行是逻辑最后一行 */
    unsigned char px[8] = { 2, 0, 1, 0xEE,   1, 2, 0, 0xEE };
    size_t n;
    aicam_arena a;
    unsigned char *rgb = NULL;
    int w = 0, h = 0;
    aicam_status st;

    n = build_bmp(bmp, sizeof bmp, 3, 2, 8, pal, 3, px, sizeof px);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    st = aicam_bmp_decode_rgb(&a, bmp, n, &rgb, &w, &h);
    CHECK_EQ_INT(st, AICAM_OK);
    CHECK_EQ_INT(w, 3);
    CHECK_EQ_INT(h, 2);
    if (rgb != NULL) {
        /* 逻辑第一行来自文件第二行（索引 1,2,0 → 绿,蓝,红） */
        CHECK_EQ_INT(rgb[0], 0);   CHECK_EQ_INT(rgb[1], 255); CHECK_EQ_INT(rgb[2], 0);
        CHECK_EQ_INT(rgb[3], 0);   CHECK_EQ_INT(rgb[4], 0);   CHECK_EQ_INT(rgb[5], 255);
        CHECK_EQ_INT(rgb[6], 255); CHECK_EQ_INT(rgb[7], 0);   CHECK_EQ_INT(rgb[8], 0);
        /* 逻辑第二行来自文件首行（索引 2,0,1 → 蓝,红,绿） */
        CHECK_EQ_INT(rgb[9], 0);   CHECK_EQ_INT(rgb[10], 0);  CHECK_EQ_INT(rgb[11], 255);
        CHECK_EQ_INT(rgb[12], 255); CHECK_EQ_INT(rgb[13], 0); CHECK_EQ_INT(rgb[14], 0);
        CHECK_EQ_INT(rgb[15], 0);  CHECK_EQ_INT(rgb[16], 255); CHECK_EQ_INT(rgb[17], 0);
    }
}

static void case_rgb24_padding(void)
{
    unsigned char bmp[128];
    /* 2x1，stride = 8（6 字节像素 + 2 字节填充），BGR 顺序 */
    unsigned char px[8] = { 10, 20, 30,   40, 50, 60,   0xAA, 0xBB };
    size_t n;
    aicam_arena a;
    unsigned char *rgb = NULL;
    int w = 0, h = 0;

    n = build_bmp(bmp, sizeof bmp, 2, 1, 24, NULL, 0, px, sizeof px);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_bmp_decode_rgb(&a, bmp, n, &rgb, &w, &h), AICAM_OK);
    CHECK_EQ_INT(w, 2);
    if (rgb != NULL) {
        CHECK_EQ_INT(rgb[0], 30); CHECK_EQ_INT(rgb[1], 20); CHECK_EQ_INT(rgb[2], 10);
        CHECK_EQ_INT(rgb[3], 60); CHECK_EQ_INT(rgb[4], 50); CHECK_EQ_INT(rgb[5], 40);
    }
}

static void case_rgb32_topdown(void)
{
    unsigned char bmp[128];
    /* 2x2，负高度：文件首行就是逻辑首行；Alpha=0x7F 必须被忽略 */
    unsigned char px[16] = { 1, 2, 3, 0x7F,   4, 5, 6, 0x7F,
                             7, 8, 9, 0x7F,   10, 11, 12, 0x7F };
    size_t n;
    aicam_arena a;
    unsigned char *rgb = NULL;
    int w = 0, h = 0;

    n = build_bmp(bmp, sizeof bmp, 2, -2, 32, NULL, 0, px, sizeof px);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_bmp_decode_rgb(&a, bmp, n, &rgb, &w, &h), AICAM_OK);
    CHECK_EQ_INT(h, 2);
    if (rgb != NULL) {
        CHECK_EQ_INT(rgb[0], 3);  CHECK_EQ_INT(rgb[1], 2);  CHECK_EQ_INT(rgb[2], 1);
        CHECK_EQ_INT(rgb[6], 9);  CHECK_EQ_INT(rgb[7], 8);  CHECK_EQ_INT(rgb[8], 7);
    }
}

static void case_reject(void)
{
    unsigned char bmp[256];
    unsigned char pal[3] = { 0, 0, 0 };
    unsigned char px[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    size_t n;
    aicam_arena a;
    unsigned char *rgb = NULL;
    int w = 0, h = 0;

    n = build_bmp(bmp, sizeof bmp, 3, 2, 8, pal, 1, px, sizeof px);

    /* RLE8：压缩方式非 0，拒绝而不是当直读 */
    put32(bmp + 30, 1u);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_bmp_decode_rgb(&a, bmp, n, &rgb, &w, &h), AICAM_ERR_UNSUPPORTED);
    put32(bmp + 30, 0u);

    /* 16 位：位深不支持 */
    put16(bmp + 28, 16u);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_bmp_decode_rgb(&a, bmp, n, &rgb, &w, &h), AICAM_ERR_UNSUPPORTED);
    put16(bmp + 28, 8u);

    /* 平面数不是 1 */
    put16(bmp + 26, 2u);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_bmp_decode_rgb(&a, bmp, n, &rgb, &w, &h), AICAM_ERR_FORMAT);
    put16(bmp + 26, 1u);

    /* 像素区被截断：头声明 2 行，文件只剩 1 行 */
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_bmp_decode_rgb(&a, bmp, n - 8u, &rgb, &w, &h), AICAM_ERR_FORMAT);

    /* 魔数不对：分派层应当认成 unknown 而不是当 BMP 硬解 */
    CHECK(strcmp(aicam_image_magic_name(bmp, n), "bmp") == 0);
    bmp[0] = 'X';
    CHECK(strcmp(aicam_image_magic_name(bmp, n), "unknown") == 0);
}

static void case_dispatch(void)
{
    unsigned char bmp[256];
    unsigned char pal[3] = { 0, 0, 0 };
    unsigned char px[8] = { 1, 1, 1, 0, 1, 1, 1, 0 };
    size_t n;
    aicam_arena a;
    unsigned char *rgb = NULL;
    int w = 0, h = 0;

    n = build_bmp(bmp, sizeof bmp, 3, 2, 8, pal, 1, px, sizeof px);
    (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
    CHECK_EQ_INT(aicam_image_decode_rgb(&a, bmp, n, &rgb, &w, &h), AICAM_OK);
    CHECK_EQ_INT(w, 3);

    /* PNG：本版明确不支持，但错误码必须是 UNSUPPORTED，不是 FORMAT */
    {
        unsigned char png[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        CHECK(strcmp(aicam_image_magic_name(png, sizeof png), "png") == 0);
        (void)aicam_arena_init(&a, g_arena_mem, sizeof g_arena_mem);
        CHECK_EQ_INT(aicam_image_decode_rgb(&a, png, sizeof png, &rgb, &w, &h),
                     AICAM_ERR_UNSUPPORTED);
    }
}

int main(void)
{
    case_gray8_palette();
    case_rgb24_padding();
    case_rgb32_topdown();
    case_reject();
    case_dispatch();
    CHECK_SUMMARY("test_bmp");
    return 0;
}
