// SPDX-License-Identifier: GPL-2.0-or-later
// Guest vblank timeline (see ps4_vblank_clock.h).
#include "ps4_vblank_clock.h"

#include "ps4_os.h"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/thread_policy.h>
#else
#include <sched.h>
#endif
#include <pthread.h>
#include <stdatomic.h>

// libsystem caches the timebase on macOS (no system call); on Linux the ticks are nanoseconds.
static ps4_os_timebase_t timebase(void) { return ps4_os_timebase(); }

uint64_t ps4_vblank_now_ns(void) {
    const ps4_os_timebase_t tb = timebase();
    return (uint64_t)((unsigned __int128)ps4_os_ticks() * tb.numer / tb.denom);
}

uint64_t ps4_vblank_epoch_ns(void) {
    static _Atomic uint64_t epoch;
    uint64_t e = atomic_load_explicit(&epoch, memory_order_acquire);
    if (e) return e;
    uint64_t expected = 0;
    const uint64_t now = ps4_vblank_now_ns();
    return atomic_compare_exchange_strong(&epoch, &expected, now) ? now : expected;
}

void ps4_vblank_wait_until_ns(uint64_t t_ns) {
    const ps4_os_timebase_t tb = timebase();
    // rounded up: once the tick counter reaches it, ps4_vblank_now_ns() >= t_ns
    const uint64_t deadline = (uint64_t)(((unsigned __int128)t_ns * tb.denom + tb.numer - 1) / tb.numer);
    // the wait returns early when the thread is interrupted: sleep again
    while (ps4_os_ticks() < deadline) ps4_os_wait_until(deadline);
}

bool ps4_vblank_thread_realtime(void) {
#if defined(__APPLE__)
    const ps4_os_timebase_t tb = timebase();
    const uint64_t period_ns = 1000000000ull / PS4_VBLANK_HZ;
    // the work between two ticks (a vblank post, a frame's present encoding) is far below this:
    // up to 4 ms of CPU within the first 8 ms after the wake-up, preemptible
    thread_time_constraint_policy_data_t p = {
        .period = (uint32_t)(period_ns * tb.denom / tb.numer),
        .computation = (uint32_t)(4000000ull * tb.denom / tb.numer),
        .constraint = (uint32_t)(8000000ull * tb.denom / tb.numer),
        .preemptible = 1,
    };
    return thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                             (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT) == KERN_SUCCESS;
#else
    // SCHED_FIFO needs CAP_SYS_NICE or an RLIMIT_RTPRIO, which an Android app does not have:
    // then the thread gets the most urgent nice level an app may set, and the answer is false.
    const struct sched_param sp = {.sched_priority = 1};
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0) return true;
    ps4_os_set_qos(PS4_OS_QOS_INTERACTIVE);
    return false;
#endif
}
