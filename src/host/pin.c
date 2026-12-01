#include "host/pin.h"

#if defined(AICAM_PLATFORM_LINUX)
#  include <sched.h>
#  include <unistd.h>

aicam_status aicam_pin_cpu(int cpu)
{
    cpu_set_t set;

    if (cpu < 0 || cpu >= aicam_cpu_count()) {
        return AICAM_ERR_ARG;
    }
    CPU_ZERO(&set);
    CPU_SET((size_t)cpu, &set);
    /* 不需要 root；绑定失败只影响时延，不影响结论 */
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        return AICAM_ERR_UNSUPPORTED;
    }
    return AICAM_OK;
}

int aicam_current_cpu(void)
{
    return sched_getcpu();
}

int aicam_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : -1;
}
#else
aicam_status aicam_pin_cpu(int cpu)
{
    (void)cpu;
    return AICAM_ERR_UNSUPPORTED;
}

int aicam_current_cpu(void)
{
    return -1;
}

int aicam_cpu_count(void)
{
    return -1;
}
#endif
