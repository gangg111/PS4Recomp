// SPDX-License-Identifier: GPL-2.0-or-later
#include "ps4_os.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include <stdatomic.h>
#include <string.h>
#include <sys/socket.h>

#if defined(__APPLE__)
#include <execinfo.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <removefile.h>
#else
#include <ftw.h>
#include <dlfcn.h>
#include <linux/futex.h>
#include <semaphore.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>
#endif

int ps4_os_executable_path(char *buf, size_t size) {
    if (!buf || size == 0) return EINVAL;
#if defined(__APPLE__)
    uint32_t n = (uint32_t)size;
    return _NSGetExecutablePath(buf, &n) == 0 ? 0 : ENAMETOOLONG;
#else
    const ssize_t n = readlink("/proc/self/exe", buf, size);
    if (n < 0) return errno;
    if ((size_t)n >= size) return ENAMETOOLONG;
    buf[n] = '\0';
    return 0;
#endif
}

#if !defined(__APPLE__)
static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st, (void)type, (void)ftw;
    return remove(path) == 0 ? 0 : errno;
}
#endif

int ps4_os_remove_tree(const char *path) {
#if defined(__APPLE__)
    removefile_state_t state = removefile_state_alloc();
    const int r = removefile(path, state, REMOVEFILE_RECURSIVE) == 0 ? 0 : errno;
    removefile_state_free(state);
    return r;
#else
    struct stat st;
    if (lstat(path, &st) != 0) return errno;
    // children first (FTW_DEPTH), links themselves (FTW_PHYS)
    const int r = nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    return r < 0 ? errno : r;
#endif
}

struct ps4_os_sema {
#if defined(__APPLE__)
    semaphore_t sema;
#else
    sem_t sema;
#endif
};

ps4_os_sema *ps4_os_sema_create(void) {
    ps4_os_sema *s = (ps4_os_sema *)malloc(sizeof *s);
    if (!s) return NULL;
#if defined(__APPLE__)
    if (semaphore_create(mach_task_self(), &s->sema, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) {
#else
    if (sem_init(&s->sema, 0, 0) != 0) {
#endif
        free(s);
        return NULL;
    }
    return s;
}

void ps4_os_sema_destroy(ps4_os_sema *s) {
    if (!s) return;
#if defined(__APPLE__)
    semaphore_destroy(mach_task_self(), s->sema);
#else
    sem_destroy(&s->sema);
#endif
    free(s);
}

void ps4_os_sema_post(ps4_os_sema *s) {
#if defined(__APPLE__)
    semaphore_signal(s->sema);
#else
    sem_post(&s->sema);
#endif
}

void ps4_os_sema_wait(ps4_os_sema *s) {
#if defined(__APPLE__)
    // KERN_ABORTED (a signal handler ran) is a wakeup like any other.
    semaphore_wait(s->sema);
#else
    // EINTR (a signal handler ran) is a wakeup like any other.
    sem_wait(&s->sema);
#endif
}

// ---- Sockets

void ps4_os_socket_nosigpipe(int fd) {
#if defined(__APPLE__)
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
    (void)fd; // MSG_NOSIGNAL on each send
#endif
}

// ---- Backtraces

#if defined(__APPLE__)
void ps4_os_backtrace_fd(int fd) {
    void *frames[64];
    const int n = backtrace(frames, 64);
    dprintf(fd, "Call stack (%d frames):\n", n);
    backtrace_symbols_fd(frames, n, fd);
}
#else
typedef struct {
    int fd;
    int n;
} BacktraceState;

static _Unwind_Reason_Code backtrace_frame(struct _Unwind_Context *uc, void *arg) {
    BacktraceState *st = (BacktraceState *)arg;
    const uintptr_t pc = _Unwind_GetIP(uc);
    if (!pc || st->n >= 64) return _URC_END_OF_STACK;
    Dl_info di;
    if (dladdr((void *)pc, &di) && di.dli_fname) {
        dprintf(st->fd, "#%02d pc 0x%llx %s (%s+0x%llx)\n", st->n, (unsigned long long)pc, di.dli_fname,
                di.dli_sname ? di.dli_sname : "?",
                (unsigned long long)(pc - (uintptr_t)(di.dli_sname ? di.dli_saddr : di.dli_fbase)));
    } else {
        dprintf(st->fd, "#%02d pc 0x%llx\n", st->n, (unsigned long long)pc);
    }
    st->n++;
    return _URC_NO_REASON;
}

void ps4_os_backtrace_fd(int fd) {
    BacktraceState st = {fd, 0};
    dprintf(fd, "Call stack:\n");
    _Unwind_Backtrace(backtrace_frame, &st);
}
#endif

// ---- Registers of an interrupted thread

#if defined(__APPLE__) && defined(__arm64__)
uint64_t *ps4_os_uc_x(void *uc) { return ((ucontext_t *)uc)->uc_mcontext->__ss.__x; }
uint64_t ps4_os_uc_pc(const void *uc) {
    return (uint64_t)arm_thread_state64_get_pc(((const ucontext_t *)uc)->uc_mcontext->__ss);
}
uint64_t ps4_os_uc_sp(const void *uc) {
    return (uint64_t)arm_thread_state64_get_sp(((const ucontext_t *)uc)->uc_mcontext->__ss);
}
#elif defined(__linux__) && defined(__aarch64__)
uint64_t *ps4_os_uc_x(void *uc) { return (uint64_t *)((ucontext_t *)uc)->uc_mcontext.regs; }
uint64_t ps4_os_uc_pc(const void *uc) { return ((const ucontext_t *)uc)->uc_mcontext.pc; }
uint64_t ps4_os_uc_sp(const void *uc) { return ((const ucontext_t *)uc)->uc_mcontext.sp; }
#else
uint64_t *ps4_os_uc_x(void *uc) {
    (void)uc;
    return NULL;
}
uint64_t ps4_os_uc_pc(const void *uc) {
    (void)uc;
    return 0;
}
uint64_t ps4_os_uc_sp(const void *uc) {
    (void)uc;
    return 0;
}
#endif

// ---- Thread suspension

#if defined(__APPLE__)
int ps4_os_thread_suspend(pthread_t t) {
    return thread_suspend(pthread_mach_thread_np(t)) == KERN_SUCCESS ? 0 : ESRCH;
}

int ps4_os_thread_resume(pthread_t t) {
    return thread_resume(pthread_mach_thread_np(t)) == KERN_SUCCESS ? 0 : ESRCH;
}

bool ps4_os_thread_regs(pthread_t t, uint64_t x[29], uint64_t *pc) {
#if defined(__arm64__)
    arm_thread_state64_t st;
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(pthread_mach_thread_np(t), ARM_THREAD_STATE64, (thread_state_t)&st, &count) != KERN_SUCCESS)
        return false;
    memcpy(x, st.__x, 29 * sizeof(uint64_t));
    *pc = (uint64_t)arm_thread_state64_get_pc(st);
    return true;
#else
    (void)t, (void)x, (void)pc;
    return false;
#endif
}
#else
// Linux has no call that stops another thread of the process. The suspender sends the thread a
// real-time signal; its handler publishes the interrupted ucontext, tells the suspender it has
// stopped and waits on a futex until it is resumed. The handler blocks every other signal, so
// nothing else runs on the thread meanwhile (as a suspended Mach thread runs nothing).
#define PS4_OS_SIG_SUSPEND (SIGRTMIN + 5)
#define SUSPEND_SLOTS 256

typedef struct {
    pthread_t target;
    sem_t stopped;          // posted by the handler once the thread is in it
    _Atomic uint32_t go;    // futex: 1 when the thread may leave the handler
    _Atomic uint32_t left;  // futex: 1 once the handler no longer touches the record
    void *_Atomic uc;       // the interrupted context while stopped
    unsigned count;         // suspends minus resumes, guarded by g_suspend_mu
} SuspendRec;

static pthread_mutex_t g_suspend_mu = PTHREAD_MUTEX_INITIALIZER;
static SuspendRec *_Atomic g_suspended[SUSPEND_SLOTS];
static pthread_once_t g_suspend_once = PTHREAD_ONCE_INIT;

static void futex_wait(_Atomic uint32_t *w, uint32_t v) {
    syscall(SYS_futex, (uint32_t *)w, FUTEX_WAIT_PRIVATE, v, NULL, NULL, 0);
}

static void futex_wake(_Atomic uint32_t *w) { syscall(SYS_futex, (uint32_t *)w, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); }

static void suspend_handler(int sig, siginfo_t *si, void *uc) {
    (void)sig, (void)si;
    const int saved_errno = errno;
    const pthread_t self = pthread_self();
    SuspendRec *r = NULL;
    for (int i = 0; i < SUSPEND_SLOTS && !r; i++) {
        SuspendRec *c = atomic_load_explicit(&g_suspended[i], memory_order_acquire);
        if (c && pthread_equal(c->target, self) && !atomic_load_explicit(&c->go, memory_order_acquire)) r = c;
    }
    if (r) {
        atomic_store_explicit(&r->uc, uc, memory_order_release);
        sem_post(&r->stopped);
        while (!atomic_load_explicit(&r->go, memory_order_acquire)) futex_wait(&r->go, 0);
        atomic_store_explicit(&r->uc, NULL, memory_order_relaxed);
        atomic_store_explicit(&r->left, 1, memory_order_release);
        futex_wake(&r->left);
    }
    errno = saved_errno;
}

static void suspend_install(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = suspend_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigfillset(&sa.sa_mask);
    // a fault in the handler itself must still reach the crash handler
    sigdelset(&sa.sa_mask, SIGSEGV);
    sigdelset(&sa.sa_mask, SIGBUS);
    sigdelset(&sa.sa_mask, SIGILL);
    sigdelset(&sa.sa_mask, SIGTRAP);
    if (sigaction(PS4_OS_SIG_SUSPEND, &sa, NULL) != 0) {
        fprintf(stderr, "[ps4-os] sigaction(suspend signal %d) failed: %s\n", PS4_OS_SIG_SUSPEND, strerror(errno));
        abort();
    }
}

// Under g_suspend_mu.
static int suspend_find(pthread_t t) {
    for (int i = 0; i < SUSPEND_SLOTS; i++) {
        SuspendRec *c = atomic_load_explicit(&g_suspended[i], memory_order_relaxed);
        if (c && pthread_equal(c->target, t)) return i;
    }
    return -1;
}

int ps4_os_thread_suspend(pthread_t t) {
    if (pthread_equal(t, pthread_self())) return EDEADLK;
    pthread_once(&g_suspend_once, suspend_install);
    pthread_mutex_lock(&g_suspend_mu);
    const int found = suspend_find(t);
    if (found >= 0) {
        atomic_load_explicit(&g_suspended[found], memory_order_relaxed)->count++;
        pthread_mutex_unlock(&g_suspend_mu);
        return 0;
    }
    int slot = -1;
    for (int i = 0; i < SUSPEND_SLOTS && slot < 0; i++)
        if (!atomic_load_explicit(&g_suspended[i], memory_order_relaxed)) slot = i;
    SuspendRec *r = slot >= 0 ? (SuspendRec *)calloc(1, sizeof *r) : NULL;
    if (!r) {
        pthread_mutex_unlock(&g_suspend_mu);
        return EAGAIN;
    }
    r->target = t;
    r->count = 1;
    sem_init(&r->stopped, 0, 0);
    atomic_store_explicit(&g_suspended[slot], r, memory_order_release);
    const int e = pthread_kill(t, PS4_OS_SIG_SUSPEND);
    if (e != 0) {
        atomic_store_explicit(&g_suspended[slot], NULL, memory_order_relaxed);
        sem_destroy(&r->stopped);
        free(r);
        pthread_mutex_unlock(&g_suspend_mu);
        return e;
    }
    // A thread that exits with the signal pending never runs the handler (Mach answers such a
    // suspend with an error): check now and then that the thread still exists.
    for (;;) {
        struct timespec until;
        clock_gettime(CLOCK_MONOTONIC, &until);
        until.tv_nsec += 50 * 1000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_sec++;
            until.tv_nsec -= 1000000000L;
        }
        if (sem_clockwait(&r->stopped, CLOCK_MONOTONIC, &until) == 0) break;
        if (errno == ETIMEDOUT && pthread_kill(t, 0) == ESRCH) {
            atomic_store_explicit(&g_suspended[slot], NULL, memory_order_relaxed);
            sem_destroy(&r->stopped);
            free(r);
            pthread_mutex_unlock(&g_suspend_mu);
            return ESRCH;
        }
    }
    pthread_mutex_unlock(&g_suspend_mu);
    return 0;
}

int ps4_os_thread_resume(pthread_t t) {
    pthread_mutex_lock(&g_suspend_mu);
    const int slot = suspend_find(t);
    if (slot < 0) {
        pthread_mutex_unlock(&g_suspend_mu);
        return EINVAL; // not suspended
    }
    SuspendRec *r = atomic_load_explicit(&g_suspended[slot], memory_order_relaxed);
    if (--r->count > 0) {
        pthread_mutex_unlock(&g_suspend_mu);
        return 0;
    }
    atomic_store_explicit(&r->go, 1, memory_order_release);
    futex_wake(&r->go);
    while (!atomic_load_explicit(&r->left, memory_order_acquire)) futex_wait(&r->left, 0);
    atomic_store_explicit(&g_suspended[slot], NULL, memory_order_relaxed);
    pthread_mutex_unlock(&g_suspend_mu);
    sem_destroy(&r->stopped);
    free(r);
    return 0;
}

bool ps4_os_thread_regs(pthread_t t, uint64_t x[29], uint64_t *pc) {
#if defined(__aarch64__)
    bool ok = false;
    pthread_mutex_lock(&g_suspend_mu);
    const int slot = suspend_find(t);
    if (slot >= 0) {
        void *uc = atomic_load_explicit(&atomic_load_explicit(&g_suspended[slot], memory_order_relaxed)->uc,
                                        memory_order_acquire);
        if (uc) {
            memcpy(x, ps4_os_uc_x(uc), 29 * sizeof(uint64_t));
            *pc = ps4_os_uc_pc(uc);
            ok = true;
        }
    }
    pthread_mutex_unlock(&g_suspend_mu);
    return ok;
#else
    (void)t, (void)x, (void)pc;
    return false;
#endif
}
#endif
