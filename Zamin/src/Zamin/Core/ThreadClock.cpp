#include "Zamin/Core/ThreadClock.h"
#include "Zamin/Core/Base.h"

#if ZM_PLATFORM_LINUX
    #include <sys/resource.h>
    #include <time.h>
#endif

namespace Zamin {

    ThreadClock::Sample ThreadClock::Now()
    {
        Sample sample;
#if ZM_PLATFORM_LINUX
        timespec cpu{};
        rusage usage{};
        if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu) != 0 || getrusage(RUSAGE_THREAD, &usage) != 0)
            return sample;
        sample.CpuMilliseconds = (double)cpu.tv_sec * 1e3 + (double)cpu.tv_nsec / 1e6;
        sample.Waits = (uint64_t)usage.ru_nvcsw;
        sample.Preemptions = (uint64_t)usage.ru_nivcsw;
        sample.Valid = true;
#endif
        return sample;
    }

}
