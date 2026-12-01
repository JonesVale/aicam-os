#include "host/clock.h"

#if defined(AICAM_PLATFORM_LINUX)
#  include <time.h>

aicam_ns aicam_now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (aicam_ns)ts.tv_sec * 1000000000LL + (aicam_ns)ts.tv_nsec;
}
#elif defined(AICAM_PLATFORM_WINDOWS)
#  include <windows.h>

aicam_ns aicam_now_ns(void)
{
    LARGE_INTEGER counter;
    LARGE_INTEGER freq;
    static double ticks_to_ns = 0.0;

    if (ticks_to_ns == 0.0) {
        QueryPerformanceFrequency(&freq);
        ticks_to_ns = 1000000000.0 / (double)freq.QuadPart;
    }
    QueryPerformanceCounter(&counter);
    return (aicam_ns)((double)counter.QuadPart * ticks_to_ns);
}
#endif
