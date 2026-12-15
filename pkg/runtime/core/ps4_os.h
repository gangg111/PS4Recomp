// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host operating system services the runtime needs, for macOS (Mach, libdispatch, QoS) and
// for Linux/Android (POSIX, Linux system calls). Each function is a thin wrapper with the same
// meaning on both systems; where the systems differ, the comment says how.
#ifndef PS4_OS_H
#define PS4_OS_H

#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <time.h>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#include <os/lock.h>
#include <pthread/qos.h>
#else
#include <errno.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ---- Time

// A monotonic tick counter that does not count system sleep: mach_absolute_time on macOS,
// CLOCK_MONOTONIC in nanoseconds on Linux.
static inline uint64_t ps4_os_ticks(void) {
#if defined(__APPLE__)
    return mach_absolute_time();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

// ticks * numer / denom = nanoseconds.
typedef struct {
    uint32_t numer, denom;
} ps4_os_timebase_t;

static inline ps4_os_timebase_t ps4_os_timebase(void) {
#if defined(__APPLE__)
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return (ps4_os_timebase_t){tb.numer, tb.denom};
#else
    return (ps4_os_timebase_t){1, 1};
#endif
}

// Sleeps until ps4_os_ticks() reaches deadline; may return early (a signal), callers loop.
static inline void ps4_os_wait_until(uint64_t deadline) {
#if defined(__APPLE__)
    mach_wait_until(deadline);
#else
    const struct timespec ts = {.tv_sec = (time_t)(deadline / 1000000000ull),
                                .tv_nsec = (long)(deadline % 1000000000ull)};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
#endif
}

// Monotonic nanoseconds without system sleep: CLOCK_UPTIME_RAW on macOS, CLOCK_MONOTONIC on
// Linux (which does not count suspend either).
static inline uint64_t ps4_os_uptime_ns(void) {
#if defined(__APPLE__)
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
    return ps4_os_ticks();
#endif
}

// The modification and access times of a stat result.
#if defined(__APPLE__)
#define PS4_OS_ST_MTIM(st) ((st)->st_mtimespec)
#define PS4_OS_ST_ATIM(st) ((st)->st_atimespec)
#define PS4_OS_ST_CTIM(st) ((st)->st_ctimespec)
#else
#define PS4_OS_ST_MTIM(st) ((st)->st_mtim)
#define PS4_OS_ST_ATIM(st) ((st)->st_atim)
#define PS4_OS_ST_CTIM(st) ((st)->st_ctim)
#endif

// ---- Locks and waits

// A small lock for short critical sections: os_unfair_lock on macOS, a futex-based mutex
// (bionic or glibc pthread_mutex_t) on Linux.
#if defined(__APPLE__)
typedef os_unfair_lock ps4_os_lock_t;
#define PS4_OS_LOCK_INIT OS_UNFAIR_LOCK_INIT
static inline void ps4_os_lock(ps4_os_lock_t *l) { os_unfair_lock_lock(l); }
static inline void ps4_os_unlock(ps4_os_lock_t *l) { os_unfair_lock_unlock(l); }
#else
typedef pthread_mutex_t ps4_os_lock_t;
#define PS4_OS_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline void ps4_os_lock(ps4_os_lock_t *l) { pthread_mutex_lock(l); }
static inline void ps4_os_unlock(ps4_os_lock_t *l) { pthread_mutex_unlock(l); }
#endif

// Waits on cond for at most rel; the result of the wait (0 or ETIMEDOUT). macOS waits relative
// to now; Linux waits until CLOCK_MONOTONIC now + rel, so neither follows wall clock changes.
static inline int ps4_os_cond_wait_rel(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *rel) {
#if defined(__APPLE__)
    return pthread_cond_timedwait_relative_np(cond, mutex, rel);
#else
    struct timespec abs;
    clock_gettime(CLOCK_MONOTONIC, &abs);
    abs.tv_sec += rel->tv_sec;
    abs.tv_nsec += rel->tv_nsec;
    if (abs.tv_nsec >= 1000000000L) {
        abs.tv_sec++;
        abs.tv_nsec -= 1000000000L;
    }
    return pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, &abs);
#endif
}

// ---- Sockets

// Whether socket addresses carry their length (sin_len, sin6_len, sun_len): BSD does, Linux not.
#if defined(__APPLE__)
#define PS4_OS_SOCKADDR_HAS_LEN 1
#else
#define PS4_OS_SOCKADDR_HAS_LEN 0
#endif

// The SOL_SOCKET option whose struct linger counts seconds: Darwin's SO_LINGER counts clock
// ticks and SO_LINGER_SEC is the BSD one; Linux's SO_LINGER counts seconds.
#if defined(__APPLE__)
#define PS4_OS_SO_LINGER_SECONDS SO_LINGER_SEC
#else
#define PS4_OS_SO_LINGER_SECONDS SO_LINGER
#endif

// Sending to a closed peer must fail with EPIPE, not raise SIGPIPE. macOS sets SO_NOSIGPIPE
// on the socket (ps4_os_socket_nosigpipe); Linux passes MSG_NOSIGNAL with every send, so each
// send, sendto and sendmsg on such a socket adds PS4_OS_SEND_NOSIGNAL to its flags.
#if defined(__APPLE__)
#define PS4_OS_SEND_NOSIGNAL 0
#else
#define PS4_OS_SEND_NOSIGNAL MSG_NOSIGNAL
#endif
void ps4_os_socket_nosigpipe(int fd);

// ---- Threads

// The calling thread's system-wide id: the Mach thread id on macOS, the kernel tid on Linux.
static inline uint64_t ps4_os_thread_id(void) {
#if defined(__APPLE__)
    uint64_t tid = 0;
    pthread_threadid_np(NULL, &tid);
    return tid;
#else
    return (uint64_t)gettid();
#endif
}

// Whether the calling thread is the process's main thread.
static inline bool ps4_os_is_main_thread(void) {
#if defined(__APPLE__)
    return pthread_main_np() != 0;
#else
    return gettid() == getpid();
#endif
}

// Names the calling thread. Linux keeps at most 15 characters and refuses longer names, so the
// name is cut there.
static inline void ps4_os_set_thread_name(const char *name) {
#if defined(__APPLE__)
    pthread_setname_np(name);
#else
    char cut[16];
    size_t n = 0;
    while (n < sizeof cut - 1 && name[n]) {
        cut[n] = name[n];
        n++;
    }
    cut[n] = '\0';
    pthread_setname_np(pthread_self(), cut);
#endif
}

// The urgency of the calling thread's work.
typedef enum {
    PS4_OS_QOS_UTILITY,     // long-running work nobody waits on
    PS4_OS_QOS_INITIATED,   // work the user waits for
    PS4_OS_QOS_INTERACTIVE, // work a frame or the audio waits for
} ps4_os_qos;

// Sets the calling thread's urgency: 0 or an errno. macOS has QoS classes. Linux has the nice
// value of the thread; the values are Android's THREAD_PRIORITY_BACKGROUND (10), _DISPLAY (-4)
// and _URGENT_DISPLAY (-8), the levels Android gives its own UI and render threads.
static inline int ps4_os_set_qos(ps4_os_qos q) {
#if defined(__APPLE__)
    static const qos_class_t cls[] = {QOS_CLASS_UTILITY, QOS_CLASS_USER_INITIATED, QOS_CLASS_USER_INTERACTIVE};
    return pthread_set_qos_class_self_np(cls[q], 0);
#else
    static const int nice[] = {10, -4, -8};
    return setpriority(PRIO_PROCESS, (id_t)gettid(), nice[q]) == 0 ? 0 : errno;
#endif
}

// The path of the running executable in buf (NUL-terminated): 0, or an errno.
int ps4_os_executable_path(char *buf, size_t size);

// Deletes path and, for a directory, everything in it (symbolic links are removed, not
// followed): 0, or the errno of the first failure (ENOENT when path does not exist).
int ps4_os_remove_tree(const char *path);

// Writes the host call stack of the calling thread to fd, one frame a line. Only for crash reports.
void ps4_os_backtrace_fd(int fd);

// ---- Signals and suspension

// The host signal that interrupts a thread so it handles a pending guest signal. SIGUSR1 on
// macOS. On Linux a real-time signal: Android's runtime blocks SIGUSR1 in its threads (the
// signal catcher waits for it), so threads started from it would never see it.
#if defined(__APPLE__)
#define PS4_OS_SIG_WAKE SIGUSR1
#else
#define PS4_OS_SIG_WAKE (SIGRTMIN + 4)
#endif

// Stops another thread where it is (counted: each suspend needs a resume) and returns once it
// has stopped; 0 or an errno. macOS suspends the Mach thread. Linux interrupts the thread with
// a real-time signal whose handler waits, with every other signal blocked, until it is resumed.
int ps4_os_thread_suspend(pthread_t t);
int ps4_os_thread_resume(pthread_t t);

// The AArch64 registers x0..x28 and pc of a thread stopped by ps4_os_thread_suspend: false when
// they cannot be read (not stopped, or another architecture).
bool ps4_os_thread_regs(pthread_t t, uint64_t x[29], uint64_t *pc);

// The AArch64 registers x0..x28 (writable: a handler may change what the thread resumes with)
// and pc of the interrupted code, from the ucontext a SA_SIGINFO handler receives. NULL and 0
// on another architecture.
uint64_t *ps4_os_uc_x(void *uc);
uint64_t ps4_os_uc_pc(const void *uc);
uint64_t ps4_os_uc_sp(const void *uc);

// A counting semaphore one thread waits on while others (and signal handlers) post it: a Mach
// semaphore on macOS, a POSIX unnamed semaphore on Linux. Both posts are async-signal-safe.
typedef struct ps4_os_sema ps4_os_sema;
ps4_os_sema *ps4_os_sema_create(void);
void ps4_os_sema_destroy(ps4_os_sema *s);
void ps4_os_sema_post(ps4_os_sema *s);
// Returns after a post, or early when a signal handler ran in this thread (callers re-check).
void ps4_os_sema_wait(ps4_os_sema *s);

#ifdef __cplusplus
}
#endif

#endif
