#include "host/cpu.h"

#if defined(AICAM_ARCH_X86_64) && defined(__GNUC__)
#  include <cpuid.h>

static unsigned long long read_xcr0(void)
{
    unsigned int eax;
    unsigned int edx;

    __asm__ __volatile__("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return ((unsigned long long)edx << 32) | (unsigned long long)eax;
}

void aicam_cpu_probe(aicam_cpu_info *out)
{
    unsigned int eax = 0;
    unsigned int ebx = 0;
    unsigned int ecx = 0;
    unsigned int edx = 0;
    unsigned long long xcr0;

    out->has_avx2 = 0;
    out->has_fma = 0;
    out->has_f16c = 0;
    out->has_avx512f = 0;
    out->ymm_state_enabled = 0;

    if (!__get_cpuid(1u, &eax, &ebx, &ecx, &edx)) {
        return;
    }
    out->has_fma = (ecx >> 12) & 1u;    /* FMA3 */
    out->has_f16c = (ecx >> 29) & 1u;   /* F16C */

    if (__get_cpuid_max(0u, NULL) >= 7u) {
        __cpuid_count(7u, 0u, eax, ebx, ecx, edx);
        out->has_avx2 = (ebx >> 5) & 1u;
        out->has_avx512f = (ebx >> 16) & 1u;
    }

    /* XCR0 bit1=SSE, bit2=AVX：两者都置位才允许使用 YMM 寄存器 */
    xcr0 = read_xcr0();
    out->ymm_state_enabled = ((xcr0 & 0x6u) == 0x6u) ? 1 : 0;
}

aicam_status aicam_cpu_require(void)
{
    aicam_cpu_info info;

    aicam_cpu_probe(&info);
    if (!info.has_avx2 || !info.has_fma || !info.has_f16c) {
        return AICAM_ERR_UNSUPPORTED;
    }
    if (!info.ymm_state_enabled) {
        return AICAM_ERR_UNSUPPORTED;
    }
    return AICAM_OK;
}
#else
void aicam_cpu_probe(aicam_cpu_info *out)
{
    out->has_avx2 = 0;
    out->has_fma = 0;
    out->has_f16c = 0;
    out->has_avx512f = 0;
    out->ymm_state_enabled = 0;
}

aicam_status aicam_cpu_require(void)
{
    return AICAM_ERR_UNSUPPORTED;
}
#endif
