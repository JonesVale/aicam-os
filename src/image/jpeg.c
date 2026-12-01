#include "image/jpeg.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef AICAM_DEBUG
#  define DBG(...) do { (void)fprintf(stderr, __VA_ARGS__); } while (0)
#else
#  define DBG(...) ((void)0)
#endif

/* ---------- 常量表 ---------- */

static const int ZIGZAG[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

/* ---------- 霍夫曼表 ---------- */

typedef struct {
    int      count[17];
    int      mincode[17];
    int      maxcode[18];
    int      valptr[17];
    uint8_t  vals[256];
} huff_t;

static void huff_build(huff_t *h)
{
    int code = 0;
    int k = 0;
    int len;

    for (len = 1; len <= 16; len++) {
        h->valptr[len] = k;
        h->mincode[len] = code;
        code += h->count[len];
        k += h->count[len];
        h->maxcode[len] = h->count[len] ? code - 1 : -1;
        code <<= 1;
    }
    h->maxcode[17] = 0x7FFFFFFF;
}

/* ---------- 位读取（含 0xFF 填充与标记边界）---------- */

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    uint32_t       buf;
    int            cnt;
} bits_t;

static void bits_fill(bits_t *b)
{
    while (b->cnt <= 24) {
        uint8_t v;

        if (b->p >= b->end) {
            return;
        }
        v = *b->p;
        if (v == 0xFFu) {
            if (b->p + 1 >= b->end) {
                return;
            }
            if (b->p[1] != 0x00u) {
                return; /* 遇到标记，停止填充，由调用方处理 */
            }
            b->p += 2; /* 填充字节 FF 00 */
        } else {
            b->p += 1;
        }
        b->buf = (b->buf << 8) | (uint32_t)v;
        b->cnt += 8;
    }
}

static int bits_get(bits_t *b, int n)
{
    if (n == 0) {
        return 0;
    }
    if (b->cnt < n) {
        bits_fill(b);
    }
    if (b->cnt < n) {
        return -1;
    }
    b->cnt -= n;
    return (int)((b->buf >> (uint32_t)b->cnt) & ((1u << (uint32_t)n) - 1u));
}

static int huff_decode(bits_t *b, const huff_t *h)
{
    int code = 0;
    int len;

    for (len = 1; len <= 16; len++) {
        int bit = bits_get(b, 1);

        if (bit < 0) {
            return -1;
        }
        code = (code << 1) | bit;
        if (code >= h->mincode[len] && code <= h->maxcode[len]) {
            return (int)h->vals[h->valptr[len] + code - h->mincode[len]];
        }
    }
    return -1;
}

static int extend_value(int v, int n)
{
    if (n == 0) {
        return 0;
    }
    if (v < (1 << (n - 1))) {
        return v - (1 << n) + 1;
    }
    return v;
}

/* ---------- 解码器结构 ---------- */

typedef struct {
    int      id;
    int      h;
    int      v;
    int      tq;
    int      dc_pred;
    uint8_t *plane;
    int      stride;
    int      pw;
    int      ph;
} comp_t;

typedef struct {
    int      width;
    int      height;
    int      ncomp;
    int      hmax;
    int      vmax;
    int      restart;
    size_t   sos;             /* SOS 段起点 */
    comp_t   c[4];
    int      qn[4][64];      /* 量化表，自然顺序 */
    huff_t   hdc[4];
    huff_t   hac[4];
} dec_t;

/* ---------- IDCT ---------- */

/* 整数 IDCT（8 位精度、13 位常数、通行小数 2 位）。
 *
 * 刻意用整数而非浮点：A-04 的验收判据是"与训练侧解码器逐像素差 ≤2"，
 * 而训练侧用的是 libjpeg-turbo，其 SIMD 路径与整数慢速 IDCT 逐位等价。
 * 浮点实现的舍入差会单独吃掉 1~2 个灰度级，再经颜色矩阵放大就到 3。
 * 常数取自 JPEG 规范推荐的那一组（与 IJG 相同），运算顺序固定。 */

#define CONST_BITS 13
#define PASS1_BITS 2

#define FIX_0_298631336  2446
#define FIX_0_390180644  3196
#define FIX_0_541196100  4433
#define FIX_0_765366865  6270
#define FIX_0_899976223  7373
#define FIX_1_175875602  9633
#define FIX_1_501321110 12299
#define FIX_1_847759065 15137
#define FIX_1_961570560 16069
#define FIX_2_053119869 16819
#define FIX_2_562915447 20995
#define FIX_3_072711026 25172

/* 加法后算术右移：负数与正数同口径取整（不用浮点，避免 FMA/舍入模式干扰） */
static int dct_round(int x, int n)
{
    return (x + (1 << (n - 1))) >> n;
}

/* 一次 8 点 IDCT 蝶形，in 为 8 个系数，结果按 shift 定标写回 out */
static void idct_1d(const int *in, int *out, int shift)
{
    int tmp0;
    int tmp1;
    int tmp2;
    int tmp3;
    int tmp10;
    int tmp11;
    int tmp12;
    int tmp13;
    int z1;
    int z2;
    int z3;
    int z4;
    int z5;

    /* 偶部 */
    z2 = in[2];
    z3 = in[6];
    z1 = (z2 + z3) * FIX_0_541196100;
    tmp2 = z1 + z3 * (-FIX_1_847759065);
    tmp3 = z1 + z2 * FIX_0_765366865;

    tmp0 = (in[0] + in[4]) * (1 << CONST_BITS);
    tmp1 = (in[0] - in[4]) * (1 << CONST_BITS);

    tmp10 = tmp0 + tmp3;
    tmp13 = tmp0 - tmp3;
    tmp11 = tmp1 + tmp2;
    tmp12 = tmp1 - tmp2;

    /* 奇部 */
    tmp0 = in[7];
    tmp1 = in[5];
    tmp2 = in[3];
    tmp3 = in[1];

    z1 = tmp0 + tmp3;
    z2 = tmp1 + tmp2;
    z3 = tmp0 + tmp2;
    z4 = tmp1 + tmp3;
    z5 = (z3 + z4) * FIX_1_175875602;

    tmp0 = tmp0 * FIX_0_298631336;
    tmp1 = tmp1 * FIX_2_053119869;
    tmp2 = tmp2 * FIX_3_072711026;
    tmp3 = tmp3 * FIX_1_501321110;
    z1 = z1 * (-FIX_0_899976223);
    z2 = z2 * (-FIX_2_562915447);
    z3 = z3 * (-FIX_1_961570560);
    z4 = z4 * (-FIX_0_390180644);

    z3 += z5;
    z4 += z5;

    tmp0 += z1 + z3;
    tmp1 += z2 + z4;
    tmp2 += z2 + z3;
    tmp3 += z1 + z4;

    out[0] = dct_round(tmp10 + tmp3, shift);
    out[7] = dct_round(tmp10 - tmp3, shift);
    out[1] = dct_round(tmp11 + tmp2, shift);
    out[6] = dct_round(tmp11 - tmp2, shift);
    out[2] = dct_round(tmp12 + tmp1, shift);
    out[5] = dct_round(tmp12 - tmp1, shift);
    out[3] = dct_round(tmp13 + tmp0, shift);
    out[4] = dct_round(tmp13 - tmp0, shift);
}

/* 分离式变换：先列后行，累加次序固定，因此同一份码流在任何机器上同值 */
static void idct_block(const int *coef, uint8_t *out, int stride)
{
    int ws[64];
    int in[8];
    int o[8];
    int col;
    int row;
    int i;

    /* 第一遍：列 */
    for (col = 0; col < 8; col++) {
        int ac_zero = 1;
        for (i = 0; i < 8; i++) {
            in[i] = coef[i * 8 + col];
            if (i > 0 && in[i] != 0) {
                ac_zero = 0;
            }
        }
        if (ac_zero) {
            int dc = in[0] * (1 << PASS1_BITS);
            for (i = 0; i < 8; i++) {
                ws[i * 8 + col] = dc;
            }
        } else {
            idct_1d(in, o, CONST_BITS - PASS1_BITS);
            for (i = 0; i < 8; i++) {
                ws[i * 8 + col] = o[i];
            }
        }
    }

    /* 第二遍：行 */
    for (row = 0; row < 8; row++) {
        int ac_zero = 1;
        uint8_t *dst = out + (size_t)row * (size_t)stride;
        for (i = 0; i < 8; i++) {
            in[i] = ws[row * 8 + i];
            if (i > 0 && in[i] != 0) {
                ac_zero = 0;
            }
        }
        if (ac_zero) {
            int dc = dct_round(in[0], PASS1_BITS + 3) + 128; /* 直流偏移在限幅之前加 */
            if (dc < 0) {
                dc = 0;
            } else if (dc > 255) {
                dc = 255;
            }
            for (i = 0; i < 8; i++) {
                dst[i] = (uint8_t)dc;
            }
        } else {
            idct_1d(in, o, CONST_BITS + PASS1_BITS + 3);
            for (i = 0; i < 8; i++) {
                int v = o[i] + 128; /* 直流偏移在范围限制前加上 */
                if (v < 0) {
                    v = 0;
                } else if (v > 255) {
                    v = 255;
                }
                dst[i] = (uint8_t)v;
            }
        }
    }
}

/* ---------- 标记解析 ---------- */

static int read_u16(const uint8_t *p)
{
    return (int)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

aicam_status aicam_jpeg_info_parse(const uint8_t *data, size_t len, aicam_jpeg_info *info)
{
    size_t off = 0;

    if (data == NULL || info == NULL || len < 4u) {
        return AICAM_ERR_ARG;
    }
    if (data[0] != 0xFFu || data[1] != 0xD8u) {
        return AICAM_ERR_FORMAT;
    }
    off = 2u;
    while (off + 3u < len) {
        uint8_t marker;

        if (data[off] != 0xFFu) {
            off++;
            continue;
        }
        marker = data[off + 1u];
        off += 2u;
        if (marker == 0xD8u || marker == 0xD9u || (marker >= 0xD0u && marker <= 0xD7u)) {
            continue;
        }
        if (off + 2u > len) {
            return AICAM_ERR_FORMAT;
        }
        {
            int seg = read_u16(data + off);
            if (seg < 2) {
                return AICAM_ERR_FORMAT;
            }
            if (marker == 0xC0u) {
                size_t base = off + 2u;
                info->height = read_u16(data + base + 1u);
                info->width = read_u16(data + base + 3u);
                info->components = (int)data[base + 5u];
                return AICAM_OK;
            }
            if (marker == 0xC2u || marker == 0xC1u) {
                return AICAM_ERR_UNSUPPORTED; /* 渐进式 / 扩展顺序 */
            }
            off += (size_t)seg;
        }
    }
    return AICAM_ERR_FORMAT;
}

/* 解析到扫描头为止，返回扫描数据起始偏移；失败返回 0 */
static size_t parse_headers(const uint8_t *data, size_t len, dec_t *d)
{
    size_t off = 2u;

    if (data[0] != 0xFFu || data[1] != 0xD8u) {
        return 0;
    }
    d->ncomp = 0;
    d->restart = 0;
    d->sos = 0u;
    (void)memset(d->qn, 0, sizeof d->qn);
    (void)memset(d->hdc, 0, sizeof d->hdc);
    (void)memset(d->hac, 0, sizeof d->hac);

    while (off + 3u < len) {
        uint8_t marker;
        int     seg;

        if (data[off] != 0xFFu) {
            off++;
            continue;
        }
        marker = data[off + 1u];
        off += 2u;
        if (marker == 0xFFu) {
            off--; /* 填充字节，重新对齐 */
            continue;
        }
        if (marker == 0xD8u) {
            continue;
        }
        if (marker == 0xD9u) {
            return 0;
        }
        if (marker >= 0xD0u && marker <= 0xD7u) {
            continue;
        }
        if (off + 2u > len) {
            DBG("[hdr] off+2 > len at %zu\n", off);
            return 0;
        }
        seg = read_u16(data + off);
        DBG("[hdr] off=%zu marker=%02X seg=%d len=%zu\n", off, marker, seg, len);
        if (seg < 2 || off + (size_t)seg > len) {
            DBG("[hdr] bad seg\n");
            return 0;
        }

        switch (marker) {
        case 0xC0u: { /* SOF0 基线 */
            size_t base = off + 2u;
            int    i;
            if (base + 6u > len) {
                return 0;
            }
            d->height = read_u16(data + base + 1u);
            d->width = read_u16(data + base + 3u);
            d->ncomp = (int)data[base + 5u];
            if (d->ncomp < 1 || d->ncomp > 3 || d->width <= 0 || d->height <= 0) {
                return 0;
            }
            if (data[base] != 8u) {
                return 0; /* 仅 8 位精度 */
            }
            for (i = 0; i < d->ncomp; i++) {
                const uint8_t *cp = data + base + 6u + (size_t)i * 3u;
                d->c[i].id = (int)cp[0];
                d->c[i].h = (int)(cp[1] >> 4);
                d->c[i].v = (int)(cp[1] & 0x0Fu);
                d->c[i].tq = (int)cp[2];
                d->c[i].dc_pred = 0;
                if (d->c[i].h < 1 || d->c[i].h > 4 || d->c[i].v < 1 || d->c[i].v > 4) {
                    return 0;
                }
            }
            break;
        }
        case 0xC2u:
        case 0xC1u:
            return 0; /* 渐进式不支持 */
        case 0xC4u: { /* DHT */
            size_t pos = off + 2u;
            size_t end = off + (size_t)seg;
            while (pos + 17u <= end) {
                int     tc = (int)(data[pos] >> 4);
                int     th = (int)(data[pos] & 0x0Fu);
                int     total = 0;
                int     i;
                huff_t *h;
                if (tc > 1 || th > 3) {
                    return 0;
                }
                h = (tc == 0) ? &d->hdc[th] : &d->hac[th];
                for (i = 1; i <= 16; i++) {
                    h->count[i] = (int)data[pos + (size_t)i];
                    total += h->count[i];
                }
                if (total > 256 || pos + 17u + (size_t)total > end) {
                    return 0;
                }
                for (i = 0; i < total; i++) {
                    h->vals[i] = data[pos + 17u + (size_t)i];
                }
                huff_build(h);
                pos += 17u + (size_t)total;
            }
            break;
        }
        case 0xDBu: { /* DQT */
            size_t pos = off + 2u;
            size_t end = off + (size_t)seg;
            while (pos + 65u <= end) {
                int pq = (int)(data[pos] >> 4);
                int tq = (int)(data[pos] & 0x0Fu);
                int k;
                if (pq != 0 || tq > 3) {
                    return 0;
                }
                for (k = 0; k < 64; k++) {
                    int q = (int)data[pos + 1u + (size_t)k];
                    d->qn[tq][ZIGZAG[k]] = q; /* 直接写成自然顺序 */
                }
                pos += 65u;
            }
            break;
        }
        case 0xDDu: /* DRI */
            if (off + 4u > len) {
                return 0;
            }
            d->restart = read_u16(data + off + 2u);
            break;
        case 0xDAu: { /* SOS */
            int    ns = (int)data[off + 2u];
            if (ns < 1 || ns > 4) {
                return 0;
            }
            d->sos = off;
            return off + 6u + (size_t)ns * 2u;
        }
        default:
            break;
        }
        off += (size_t)seg;
    }
    return 0;
}

/* ---------- 块解码 ---------- */

static int decode_block(bits_t *b, dec_t *d, comp_t *c, int *coef, int dc_tab, int ac_tab)
{
    int   t;
    int   s;
    int   k;

    (void)memset(coef, 0, 64u * sizeof(int));

    t = huff_decode(b, &d->hdc[dc_tab]);
    if (t < 0) {
        return -1;
    }
    s = bits_get(b, t);
    if (s < 0 && t > 0) {
        return -1;
    }
    c->dc_pred += extend_value(s, t);
    coef[0] = c->dc_pred * d->qn[c->tq][0];

    k = 1;
    while (k < 64) {
        int rs = huff_decode(b, &d->hac[ac_tab]);
        int r;
        int sz;

        if (rs < 0) {
            return -1;
        }
        r = rs >> 4;
        sz = rs & 15;
        if (sz == 0) {
            if (r == 15) {
                k += 16;
                continue;
            }
            break; /* EOB */
        }
        k += r;
        if (k > 63) {
            return -1;
        }
        {
            int v = bits_get(b, sz);
            if (v < 0) {
                return -1;
            }
            coef[ZIGZAG[k]] = extend_value(v, sz) * d->qn[c->tq][ZIGZAG[k]];
        }
        k++;
    }
    return 0;
}

/* ---------- 主解码 ---------- */

aicam_status aicam_jpeg_decode_rgb(aicam_arena *a,
                                   const uint8_t *data, size_t len,
                                   uint8_t **rgb, int *width, int *height)
{
    dec_t      d;
    size_t     scan_off;
    int        scan_comp[4];
    int        scan_dc[4];
    int        scan_ac[4];
    int        ns;
    int        mcu_cols;
    int        mcu_rows;
    int        i;
    int        mx;
    int        my;
    int        mcu = 0;
    int        rst = 0;
    bits_t     b;
    uint8_t   *out;
    int        out_stride;

    if (a == NULL || data == NULL || rgb == NULL || width == NULL || height == NULL) {
        return AICAM_ERR_ARG;
    }
    scan_off = parse_headers(data, len, &d);
    if (scan_off == 0u) {
        return AICAM_ERR_FORMAT;
    }
    DBG("[dbg] scan_off=%zu sos=%zu ncomp=%d %dx%d hmax?\n",
        scan_off, d.sos, d.ncomp, d.width, d.height);

    /* 扫描分量映射 */
    ns = (int)data[d.sos + 2u];
    if (ns < 1 || ns > d.ncomp) {
        return AICAM_ERR_FORMAT;
    }
    for (i = 0; i < ns; i++) {
        int cs = (int)data[d.sos + 3u + (size_t)i * 2u];
        int tt = (int)data[d.sos + 4u + (size_t)i * 2u];
        int j;
        scan_comp[i] = -1;
        for (j = 0; j < d.ncomp; j++) {
            if (d.c[j].id == cs) {
                scan_comp[i] = j;
                break;
            }
        }
        if (scan_comp[i] < 0) {
            return AICAM_ERR_FORMAT;
        }
        scan_dc[i] = (tt >> 4) & 3;
        scan_ac[i] = tt & 3;
        DBG("[dbg] comp[%d] id=%d h=%d v=%d dc=%d ac=%d dccount=%d account=%d\n",
            i, d.c[scan_comp[i]].id, d.c[scan_comp[i]].h, d.c[scan_comp[i]].v,
            scan_dc[i], scan_ac[i],
            d.hdc[scan_dc[i]].count[1], d.hac[scan_ac[i]].count[1]);
    }

    /* 采样上限与平面尺寸（按 8 像素块补齐） */
    d.hmax = 1;
    d.vmax = 1;
    for (i = 0; i < d.ncomp; i++) {
        if (d.c[i].h > d.hmax) {
            d.hmax = d.c[i].h;
        }
        if (d.c[i].v > d.vmax) {
            d.vmax = d.c[i].v;
        }
    }
    mcu_cols = (d.width + 8 * d.hmax - 1) / (8 * d.hmax);
    mcu_rows = (d.height + 8 * d.vmax - 1) / (8 * d.vmax);
    for (i = 0; i < d.ncomp; i++) {
        d.c[i].pw = mcu_cols * d.c[i].h * 8;
        d.c[i].ph = mcu_rows * d.c[i].v * 8;
        d.c[i].stride = d.c[i].pw;
        d.c[i].plane = (uint8_t *)aicam_arena_alloc(a, (size_t)d.c[i].pw * (size_t)d.c[i].ph, 64u);
        if (d.c[i].plane == NULL) {
            return AICAM_ERR_NOMEM;
        }
        (void)memset(d.c[i].plane, 128, (size_t)d.c[i].pw * (size_t)d.c[i].ph);
        d.c[i].dc_pred = 0;
    }

    b.p = data + scan_off;
    b.end = data + len;
    b.buf = 0;
    b.cnt = 0;

    for (my = 0; my < mcu_rows; my++) {
        for (mx = 0; mx < mcu_cols; mx++) {
            if (d.restart > 0 && mcu > 0 && (mcu % d.restart) == 0) {
                int ci;
                for (ci = 0; ci < d.ncomp; ci++) {
                    d.c[ci].dc_pred = 0;
                }
                b.cnt = 0;
                b.buf = 0;
                while (b.p + 1 < b.end) {
                    if (b.p[0] == 0xFFu && b.p[1] == (uint8_t)(0xD0u + (uint8_t)rst)) {
                        b.p += 2;
                        break;
                    }
                    b.p++;
                }
                rst = (rst + 1) & 7;
            }
            {
                int si;
                for (si = 0; si < ns; si++) {
                    comp_t *c = &d.c[scan_comp[si]];
                    int     by;
                    int     bx;

                    for (by = 0; by < c->v; by++) {
                        for (bx = 0; bx < c->h; bx++) {
                            uint8_t *dst;
                            int      coef[64];

                            dst = c->plane
                                  + (size_t)((my * c->v + by) * 8) * (size_t)c->stride
                                  + (size_t)((mx * c->h + bx) * 8);
                            if (decode_block(&b, &d, c, coef, scan_dc[si], scan_ac[si]) != 0) {
                                DBG("[dbg] block fail mcu(%d,%d) comp=%d bits=%d\n", mx, my, scan_comp[si], b.cnt);
                                return AICAM_ERR_FORMAT;
                            }
                            idct_block(coef, dst, c->stride);
                        }
                    }
                }
            }
            mcu++;
        }
    }

    /* 输出 RGB */
    out_stride = d.width * 3;
    out = (uint8_t *)aicam_arena_alloc(a, (size_t)out_stride * (size_t)d.height, 64u);
    if (out == NULL) {
        return AICAM_ERR_NOMEM;
    }

    for (i = 0; i < d.height; i++) {
        int x;
        for (x = 0; x < d.width; x++) {
            uint8_t *px = out + (size_t)i * (size_t)out_stride + (size_t)x * 3u;
            if (d.ncomp == 1) {
                uint8_t y = d.c[0].plane[(size_t)i * (size_t)d.c[0].stride + (size_t)x];
                px[0] = y;
                px[1] = y;
                px[2] = y;
            } else {
                int cy = (i * d.c[1].v) / d.vmax;
                int cx = (x * d.c[1].h) / d.hmax;
                int y = (int)d.c[0].plane[(size_t)i * (size_t)d.c[0].stride + (size_t)x];
                int cb = (int)d.c[1].plane[(size_t)cy * (size_t)d.c[1].stride + (size_t)cx] - 128;
                int cr = (int)d.c[2].plane[(size_t)((i * d.c[2].v) / d.vmax) * (size_t)d.c[2].stride
                                           + (size_t)((x * d.c[2].h) / d.hmax)] - 128;
                /* 与 IJG 参考实现的定点口径逐项对齐：
                 * R/B 先各自加半再算术右移；G 的两项在 16 位标度上合并后加半右移。 */
                int r = y + ((91882 * cr + 32768) >> 16);
                int g = y + ((-22554 * cb + 32768 - 46802 * cr) >> 16);
                int bl = y + ((116130 * cb + 32768) >> 16);
                if (r < 0) { r = 0; } else if (r > 255) { r = 255; }
                if (g < 0) { g = 0; } else if (g > 255) { g = 255; }
                if (bl < 0) { bl = 0; } else if (bl > 255) { bl = 255; }
                px[0] = (uint8_t)r;
                px[1] = (uint8_t)g;
                px[2] = (uint8_t)bl;
            }
        }
    }

    *rgb = out;
    *width = d.width;
    *height = d.height;
    return AICAM_OK;
}
