#pragma once

// What the calling thread itself has used: its CPU time and how often the scheduler took it off the
// CPU. Wall time (Stopwatch) also counts the time a thread was runnable but not running - preempted by
// other threads of the machine, or its virtual CPU stolen by the hypervisor - which says nothing about
// the work the thread did; a sleep in a blocking wait (a lock, a fence, file IO) shows as a voluntary
// switch.
//
//     const ThreadClock::Sample before = ThreadClock::Now();
//     UploadPiece();
//     const ThreadClock::Sample spent = ThreadClock::Now() - before;
//     // spent.CpuMilliseconds: the piece's own work; spent.Waits > 0: it blocked

#include <cstdint>

namespace Zamin {

    class ThreadClock
    {
    public:
        struct Sample
        {
            double CpuMilliseconds = 0.0; ///< on the CPU (the hypervisor's steal not included where the kernel accounts it)
            uint64_t Waits = 0;           ///< voluntary context switches: the thread slept (blocked)
            uint64_t Preemptions = 0;     ///< involuntary context switches: the scheduler took the CPU away
            bool Valid = false;           ///< false: the platform cannot tell (all zero)

            Sample operator-(const Sample& earlier) const
            {
                return { CpuMilliseconds - earlier.CpuMilliseconds, Waits - earlier.Waits, Preemptions - earlier.Preemptions, Valid && earlier.Valid };
            }
        };

        /// The calling thread's totals so far (Linux; elsewhere an invalid sample).
        static Sample Now();
    };

}
