#include "image/bmp.h"

#include <string.h>

/* 与 JPEG 侧同一条口径：宽度/高度上限写死，避免一份畸形头把竞技场吃穿。
 * 1216 x 2160（客户样品）远小于上限；上限存在的意义是把“明显不是照片”的头挡在外面。 */
#define BMP_MAX_DIM   32768
#define BMP_MAX_PIX   268435456L   /* 2^28 像素，RGB888 约 768MB，超出即判畸形 */

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

aicam_status aicam_bmp_decode_rgb(aicam_arena *a,
                                 const uint8_t *data, size_t len,
                                 uint8_t **rgb, int *width, int *height)
{
    uint32_t off;
    uint32_t dib;
    int32_t  w;
    int32_t  h_raw;
    uint16_t planes;
    uint16_t bpp;
    uint32_t comp;
    uint32_t clr_used;
    int      h;
    int      topdown;
    size_t   stride;
    size_t   need;
    size_t   px;
    int      y;
    uint8_t *out;
    const uint8_t *pal;
    uint32_t pal_n;

    if (a == NULL || data == NULL || rgb == NULL || width == NULL || height == NULL) {
        return AICAM_ERR_ARG;
    }
    /* 最短的 BMP 是 14 字节文件头 + 40 字节 DIB，再加至少一行像素 */
    if (len < 54u || data[0] != 'B' || data[1] != 'M') {
        return AICAM_ERR_FORMAT;
    }

    off   = rd_u32(data + 10);
    dib   = rd_u32(data + 14);
    if (dib < 40u || (size_t)14 + dib > len) {
        return AICAM_ERR_UNSUPPORTED;   /* OS/2 12 字节头等老格式，不做兼容 */
    }
    w      = (int32_t)rd_u32(data + 18);
    h_raw  = (int32_t)rd_u32(data + 22);
    planes = rd_u16(data + 26);
    bpp    = rd_u16(data + 28);
    comp   = rd_u32(data + 30);
    clr_used = rd_u32(data + 46);

    if (planes != 1u) {
        return AICAM_ERR_FORMAT;
    }
    if (comp != 0u) {
        /* RLE4/RLE8 与 BITFIELDS：像素布局与直读不同，按 24 位直读会得到错图 */
        return AICAM_ERR_UNSUPPORTED;
    }
    if (bpp != 8u && bpp != 24u && bpp != 32u) {
        return AICAM_ERR_UNSUPPORTED;
    }
    if (w <= 0 || h_raw == 0) {
        return AICAM_ERR_FORMAT;
    }
    topdown = (h_raw < 0) ? 1 : 0;
    h = topdown ? -h_raw : h_raw;
    if (w > BMP_MAX_DIM || h > BMP_MAX_DIM || (long)w * (long)h > BMP_MAX_PIX) {
        return AICAM_ERR_FORMAT;
    }

    stride = (((size_t)w * (size_t)bpp + 31u) / 32u) * 4u;
    px     = (size_t)w * (size_t)h;
    need   = (size_t)off + stride * (size_t)h;
    if ((size_t)off > len || need > len) {
        return AICAM_ERR_FORMAT;   /* 头声明的像素区比文件长：截断/伪造 */
    }

    pal   = NULL;
    pal_n = 0u;
    if (bpp == 8u) {
        pal_n = (clr_used != 0u) ? clr_used : 256u;
        if (pal_n > 256u || (size_t)14 + dib + (size_t)pal_n * 4u > (size_t)off) {
            return AICAM_ERR_FORMAT;
        }
        pal = data + 14 + dib;
    }

    out = (uint8_t *)aicam_arena_alloc(a, px * 3u, 64u);
    if (out == NULL) {
        return AICAM_ERR_NOMEM;
    }

    for (y = 0; y < h; y++) {
        const uint8_t *row;
        uint8_t       *dst;
        int            x;

        row = data + (size_t)off + (size_t)(topdown ? y : (h - 1 - y)) * stride;
        dst = out + (size_t)y * (size_t)w * 3u;
        switch (bpp) {
        case 8u:
            for (x = 0; x < w; x++) {
                uint32_t v = row[x];
                if (pal != NULL && v < pal_n) {
                    /* 调色板项顺序是 B,G,R,A：写盘时按 Windows 约定 */
                    const uint8_t *e = pal + (size_t)v * 4u;
                    dst[(size_t)x * 3u + 0u] = e[2];
                    dst[(size_t)x * 3u + 1u] = e[1];
                    dst[(size_t)x * 3u + 2u] = e[0];
                } else {
                    /* 调色板条目不足时按灰度解释：8 位 BMP 的常见退化形态 */
                    dst[(size_t)x * 3u + 0u] = (uint8_t)v;
                    dst[(size_t)x * 3u + 1u] = (uint8_t)v;
                    dst[(size_t)x * 3u + 2u] = (uint8_t)v;
                }
            }
            break;
        case 24u:
            for (x = 0; x < w; x++) {
                dst[(size_t)x * 3u + 0u] = row[(size_t)x * 3u + 2u];
                dst[(size_t)x * 3u + 1u] = row[(size_t)x * 3u + 1u];
                dst[(size_t)x * 3u + 2u] = row[(size_t)x * 3u + 0u];
            }
            break;
        default:   /* 32u：Alpha 不参与判定，取 BGR，与 24 位同一口径 */
            for (x = 0; x < w; x++) {
                dst[(size_t)x * 3u + 0u] = row[(size_t)x * 4u + 2u];
                dst[(size_t)x * 3u + 1u] = row[(size_t)x * 4u + 1u];
                dst[(size_t)x * 3u + 2u] = row[(size_t)x * 4u + 0u];
            }
            break;
        }
    }

    *rgb    = out;
    *width  = (int)w;
    *height = h;
    return AICAM_OK;
}
