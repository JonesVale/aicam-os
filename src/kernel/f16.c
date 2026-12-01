/* kernel/f16.c —— 纯整数 f16 转换（A-08 前置） */
#include "kernel/f16.h"

#include <string.h>

/* 除以 2^n 并按"四舍五入到偶"取整；n 可为负（左移） */
static uint64_t round_shift(uint64_t x, int n)
{
    uint64_t q;
    uint64_t rest;
    uint64_t half;

    if (n <= 0) {
        return x << (unsigned)(-n);
    }
    if (n > 40) {
        return 0u; /* 远小于半 ulp，直接归零 */
    }
    half = (uint64_t)1u << (unsigned)(n - 1);
    q = x >> (unsigned)n;
    rest = x & (((uint64_t)1u << (unsigned)n) - 1u);
    if (rest > half || (rest == half && (q & 1u) != 0u)) {
        q++;
    }
    return q;
}

uint16_t aicam_f32_to_f16(float v)
{
    uint32_t x;
    uint16_t sign;
    uint32_t exp;
    uint32_t mant;
    int      e;

    (void)memcpy(&x, &v, sizeof x);
    sign = (uint16_t)((x >> 16) & 0x8000u);
    exp = (x >> 23) & 0xFFu;
    mant = x & 0x7FFFFFu;

    if (exp == 0xFFu) {                       /* Inf / NaN */
        if (mant == 0u) {
            return sign | 0x7C00u;
        }
        /* NaN 必须仍是 NaN（尾数不得为 0），否则会把非有限值伪装成 Inf */
        return (uint16_t)(sign | 0x7C00u | 0x0200u | (uint16_t)(mant >> 13));
    }
    if (exp == 0u) {                          /* f32 次正规或零，全都落在 f16 零附近 */
        return sign;
    }

    e = (int)exp - 127;
    mant |= 0x800000u;                        /* 补上隐含的整数位，得到 24 位有效数 */

    if (e >= -14) {                           /* 结果落在 f16 正规区 */
        uint64_t keep;
        if (e > 15) {
            return sign | 0x7C00u;            /* 直接上溢到 Inf，不留尾数位 */
        }
        keep = round_shift(mant, 13);         /* 11 位（含隐含的整数位） */
        if (keep >= 0x800u) {                 /* 1.111…进位成 10.000，指数加一 */
            keep = 0x400u;
            e++;
            if (e > 15) {
                return sign | 0x7C00u;        /* 上溢到 Inf */
            }
        }
        return (uint16_t)(sign | (uint16_t)((e + 15) << 10) | (uint16_t)(keep & 0x3FFu));
    }

    /* f16 次正规区：值 = mant16 * 2^-24 */
    {
        int      shift = -e - 1;              /* e=-15 → 14，e=-24 → 23 */
        uint64_t q = round_shift(mant, shift);
        if (q >= 0x400u) {
            return sign | 0x0400u;            /* 进位成最小正规数 */
        }
        return (uint16_t)(sign | (uint16_t)q);
    }
}

float aicam_f16_to_f32(uint16_t h)
{
    uint32_t sign = ((uint32_t)h & 0x8000u) << 16;
    uint32_t exp = ((uint32_t)h >> 10) & 0x1Fu;
    uint32_t mant = (uint32_t)h & 0x3FFu;
    uint32_t bits;

    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;                       /* ±0 */
        } else {
            /* 次正规：把尾数左移直到出现最高位，指数随之递减 */
            int e = -14;
            while ((mant & 0x400u) == 0u) {
                mant <<= 1;
                e--;
            }
            mant &= 0x3FFu;
            bits = sign | (uint32_t)((e + 127) << 23) | (mant << 13);
        }
    } else if (exp == 0x1Fu) {
        bits = sign | 0x7F800000u | (mant << 13); /* Inf 或 NaN，尾数原样搬过去 */
    } else {
        bits = sign | (uint32_t)((exp + 127u - 15u) << 23) | (mant << 13);
    }

    {
        float f;
        (void)memcpy(&f, &bits, sizeof f);
        return f;
    }
}
