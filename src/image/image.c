#include "image/image.h"

#include "image/bmp.h"
#include "image/jpeg.h"

#include <string.h>

const char *aicam_image_magic_name(const uint8_t *data, size_t len)
{
    if (data == NULL || len < 4u) {
        return "unknown";
    }
    if (data[0] == 0xFFu && data[1] == 0xD8u) {
        return "jpeg";
    }
    if (data[0] == 'B' && data[1] == 'M') {
        return "bmp";
    }
    if (data[0] == 0x89u && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
        return "png";
    }
    return "unknown";
}

aicam_status aicam_image_decode_rgb(aicam_arena *a,
                                   const uint8_t *data, size_t len,
                                   uint8_t **rgb, int *width, int *height)
{
    const char *name;

    name = aicam_image_magic_name(data, len);
    if (strcmp(name, "jpeg") == 0) {
        return aicam_jpeg_decode_rgb(a, data, len, rgb, width, height);
    }
    if (strcmp(name, "bmp") == 0) {
        return aicam_bmp_decode_rgb(a, data, len, rgb, width, height);
    }
    /* PNG 需要 zlib/inflate，本版不做；返回“不支持”而不是“格式错”，
     * 因为一张合法 PNG 被报成“坏图”会把现场引到错误的排查方向。 */
    return AICAM_ERR_UNSUPPORTED;
}
