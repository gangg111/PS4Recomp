// Host test for the host operating system layer (pkg/runtime/core/ps4_os.c) and the host epoll
// backend of the guest network stack (pkg/runtime/modules/libSceNet/ps4_net_host.c). It runs the
// real runtime sources, on macOS and on Linux/Android, and exits 1 when any check fails.
//
// Android (NDK clang, run on the device from adb; the -Wl,--export-dynamic lets dladdr name the
// spinning function):
//   clang --target=aarch64-linux-android30 -D_GNU_SOURCE -O1 -Wl,--export-dynamic \
//     -I pkg/runtime/core -I pkg/runtime/modules/libSceNet tests/os_test/main.c \
//     pkg/runtime/core/ps4_os.c pkg/runtime/modules/libSceNet/ps4_net_host.c -o os_test
//   adb push os_test /data/local/tmp/ && adb shell /data/local/tmp/os_test
// macOS: the same with clang -O1 -rdynamic.

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ps4_net_host.h"
#include "ps4_net_types.h"
#include "ps4_os.h"

static int g_failed;

#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (cond) {                                                                                            \
            printf("ok    ");                                                                                  \
        } else {                                                                                               \
            printf("FAIL  ");                                                                                  \
            g_failed++;                                                                                        \
        }                                                                                                      \
        printf(__VA_ARGS__);                                                                                   \
        printf("\n");                                                                                          \
    } while (0)

static uint64_t ms_since(uint64_t start_ticks) {
    const ps4_os_timebase_t tb = ps4_os_timebase();
    return (ps4_os_ticks() - start_ticks) * tb.numer / tb.denom / 1000000u;
}

static void sleep_ms(unsigned ms) {
    const struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

// ---- Time and waits

static void test_time(void) {
    const ps4_os_timebase_t tb = ps4_os_timebase();
    uint64_t t0 = ps4_os_ticks();
    ps4_os_wait_until(t0 + 20000000ull * tb.denom / tb.numer);
    const uint64_t waited = ms_since(t0);
    CHECK(waited >= 20 && waited < 500, "ps4_os_wait_until 20 ms waited %llu ms", (unsigned long long)waited);

    const uint64_t u0 = ps4_os_uptime_ns();
    sleep_ms(10);
    const uint64_t du = (ps4_os_uptime_ns() - u0) / 1000000u;
    CHECK(du >= 10 && du < 500, "ps4_os_uptime_ns advanced %llu ms over a 10 ms sleep", (unsigned long long)du);

    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    const struct timespec rel = {0, 30 * 1000000L};
    pthread_mutex_lock(&mu);
    t0 = ps4_os_ticks();
    const int r = ps4_os_cond_wait_rel(&cv, &mu, &rel);
    const uint64_t cw = ms_since(t0);
    pthread_mutex_unlock(&mu);
    CHECK(r == ETIMEDOUT && cw >= 30 && cw < 500, "ps4_os_cond_wait_rel 30 ms: result %d, %llu ms", r,
          (unsigned long long)cw);

    ps4_os_lock_t l = PS4_OS_LOCK_INIT;
    ps4_os_lock(&l);
    ps4_os_unlock(&l);
    CHECK(true, "ps4_os_lock / ps4_os_unlock");
}

// ---- Threads

static void *name_thread(void *arg) {
    ps4_os_set_thread_name("abcdefghijklmnopqrstuvwxyz");
    char got[64] = {0};
    pthread_getname_np(pthread_self(), got, sizeof got);
    strcpy((char *)arg, got);
    return NULL;
}

static void test_threads(void) {
    CHECK(ps4_os_is_main_thread(), "ps4_os_is_main_thread on the main thread");
    CHECK(ps4_os_thread_id() != 0, "ps4_os_thread_id %llu", (unsigned long long)ps4_os_thread_id());

    char got[64] = {0};
    pthread_t t;
    pthread_create(&t, NULL, name_thread, got);
    pthread_join(t, NULL);
#if defined(__APPLE__)
    CHECK(strcmp(got, "abcdefghijklmnopqrstuvwxyz") == 0, "ps4_os_set_thread_name: \"%s\"", got);
#else
    CHECK(strcmp(got, "abcdefghijklmno") == 0, "ps4_os_set_thread_name cut to 15: \"%s\"", got);
#endif

    // Informational: whether this process may raise a thread's urgency depends on the
    // permissions it runs with (adb shell is not an app).
    static const char *names[] = {"utility", "initiated", "interactive"};
    for (int q = PS4_OS_QOS_UTILITY; q <= PS4_OS_QOS_INTERACTIVE; q++) {
        const int e = ps4_os_set_qos((ps4_os_qos)q);
        printf("info  ps4_os_set_qos(%s): %s\n", names[q], e ? strerror(e) : "ok");
    }

    char path[1024];
    const int e = ps4_os_executable_path(path, sizeof path);
    CHECK(e == 0 && strstr(path, "os_test") != NULL, "ps4_os_executable_path: %s", e ? strerror(e) : path);
    CHECK(ps4_os_executable_path(path, 4) == ENAMETOOLONG, "ps4_os_executable_path into 4 bytes: ENAMETOOLONG");
}

// ---- Suspension

static _Atomic uint64_t g_spins;
static _Atomic int g_stop_spinning;

__attribute__((noinline)) void os_test_spin_target(void) {
    while (!atomic_load_explicit(&g_stop_spinning, memory_order_relaxed))
        atomic_fetch_add_explicit(&g_spins, 1, memory_order_relaxed);
}

static void *spin_thread(void *arg) {
    (void)arg;
    os_test_spin_target();
    return NULL;
}

static void *exit_thread(void *arg) {
    (void)arg;
    return NULL;
}

static void test_suspend(void) {
    pthread_t t;
    pthread_create(&t, NULL, spin_thread, NULL);
    while (atomic_load(&g_spins) < 1000000) {
    }

    CHECK(ps4_os_thread_suspend(t) == 0, "ps4_os_thread_suspend of a running thread");
    const uint64_t a = atomic_load(&g_spins);
    sleep_ms(50);
    const uint64_t b = atomic_load(&g_spins);
    CHECK(a == b, "suspended thread makes no progress (%llu -> %llu)", (unsigned long long)a,
          (unsigned long long)b);

    uint64_t x[29], pc = 0;
    const bool got = ps4_os_thread_regs(t, x, &pc);
    Dl_info di;
    const bool named = got && dladdr((void *)(uintptr_t)pc, &di) && di.dli_sname;
    CHECK(named && strcmp(di.dli_sname, "os_test_spin_target") == 0, "ps4_os_thread_regs pc 0x%llx is in %s",
          (unsigned long long)pc, named ? di.dli_sname : "?");

    // Counted: two suspends need two resumes.
    CHECK(ps4_os_thread_suspend(t) == 0, "second ps4_os_thread_suspend");
    CHECK(ps4_os_thread_resume(t) == 0, "first ps4_os_thread_resume");
    sleep_ms(50);
    CHECK(atomic_load(&g_spins) == b, "still stopped after one of two resumes");
    CHECK(ps4_os_thread_resume(t) == 0, "second ps4_os_thread_resume");
    sleep_ms(50);
    CHECK(atomic_load(&g_spins) > b, "runs again after the last resume (%llu)", (unsigned long long)atomic_load(&g_spins));
    CHECK(ps4_os_thread_resume(t) != 0, "resume of a thread that is not suspended fails");
    CHECK(ps4_os_thread_suspend(pthread_self()) != 0, "suspend of the calling thread fails");

    atomic_store(&g_stop_spinning, 1);
    pthread_join(t, NULL);

    // An exited (not yet joined) thread: the suspend fails instead of waiting forever.
    pthread_t gone;
    pthread_create(&gone, NULL, exit_thread, NULL);
    sleep_ms(50);
    const uint64_t t0 = ps4_os_ticks();
    const int e = ps4_os_thread_suspend(gone);
    CHECK(e != 0 && ms_since(t0) < 1000, "suspend of an exited thread fails (%s) in %llu ms", strerror(e),
          (unsigned long long)ms_since(t0));
    pthread_join(gone, NULL);
}

// ---- Wake signal and semaphore

static ps4_os_sema *g_sema;
static _Atomic int g_woken;

static void wake_handler(int sig, siginfo_t *si, void *uc) {
    (void)sig, (void)si;
    CHECK(ps4_os_uc_pc(uc) != 0 && ps4_os_uc_sp(uc) != 0 && ps4_os_uc_x(uc) != NULL, "ucontext pc, sp and x0..x28");
    atomic_store(&g_woken, 1);
    ps4_os_sema_post(g_sema);
}

static void *sema_waiter(void *arg) {
    (void)arg;
    ps4_os_sema_wait(g_sema);
    return NULL;
}

static void test_wake(void) {
    g_sema = ps4_os_sema_create();
    CHECK(g_sema != NULL, "ps4_os_sema_create");
    ps4_os_sema_post(g_sema);
    ps4_os_sema_wait(g_sema);
    CHECK(true, "ps4_os_sema_post then ps4_os_sema_wait");

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = wake_handler;
    sa.sa_flags = SA_SIGINFO;
    CHECK(sigaction(PS4_OS_SIG_WAKE, &sa, NULL) == 0, "sigaction(PS4_OS_SIG_WAKE = %d)", PS4_OS_SIG_WAKE);
    pthread_t t;
    pthread_create(&t, NULL, sema_waiter, NULL);
    sleep_ms(20);
    pthread_kill(t, PS4_OS_SIG_WAKE);
    pthread_join(t, NULL); // the handler's post ends the wait
    CHECK(atomic_load(&g_woken), "PS4_OS_SIG_WAKE reached the thread and its post woke the wait");
    ps4_os_sema_destroy(g_sema);
}

// ---- Files

static void test_remove_tree(void) {
    char base[] = "/data/local/tmp/os_test_treeXXXXXX";
    char *dir = mkdtemp(access("/data/local/tmp", W_OK) == 0 ? base : strcpy(base, "/tmp/os_test_treeXXXXXX"));
    CHECK(dir != NULL, "mkdtemp %s", base);
    if (!dir) return;
    char p[512], outside[512];
    snprintf(outside, sizeof outside, "%s.keep", dir);
    close(open(outside, O_CREAT | O_WRONLY, 0600));
    snprintf(p, sizeof p, "%s/a", dir);
    mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/a/b", dir);
    mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/a/b/file", dir);
    close(open(p, O_CREAT | O_WRONLY, 0600));
    snprintf(p, sizeof p, "%s/a/link", dir);
    symlink(outside, p);

    CHECK(ps4_os_remove_tree(dir) == 0, "ps4_os_remove_tree of a tree with a link out of it");
    struct stat st;
    CHECK(lstat(dir, &st) != 0 && errno == ENOENT, "the tree is gone");
    CHECK(lstat(outside, &st) == 0, "the link's target outside the tree is kept");
    CHECK(ps4_os_remove_tree(dir) == ENOENT, "ps4_os_remove_tree of a missing path: ENOENT");
    unlink(outside);
}

__attribute__((noinline)) void os_test_backtrace_caller(void) {
    int fds[2];
    pipe(fds);
    ps4_os_backtrace_fd(fds[1]);
    close(fds[1]);
    char buf[4096] = {0};
    const ssize_t n = read(fds[0], buf, sizeof buf - 1);
    close(fds[0]);
    CHECK(n > 0 && strstr(buf, "os_test_backtrace_caller") != NULL, "ps4_os_backtrace_fd names its caller (%zd bytes)", n);
    if (g_failed) printf("%s", buf);
}

// ---- Host epoll backend of the guest network stack

static void test_net_epoll(void) {
    int sv[2];
    CHECK(ps4_net_host_create_socket_pair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "ps4_net_host_create_socket_pair");
    Ps4NetHostEpoll ep;
    CHECK(ps4_net_host_epoll_init(&ep), "ps4_net_host_epoll_init");

    Ps4NetHostEvent ev[8];
    int count = 0;
    bool woken = false;
    CHECK(ps4_net_host_epoll_set(&ep, sv[0], 7, PS4_NET_EV_IN) == 0, "epoll_set IN (add)");
    CHECK(ps4_net_host_epoll_set(&ep, sv[0], 7, PS4_NET_EV_IN | PS4_NET_EV_OUT) == 0, "epoll_set IN|OUT (modify)");
    int r = ps4_net_host_epoll_wait(&ep, ev, 8, ps4_net_host_now_ns() + 100000000LL, &count, &woken);
    CHECK(r == 0 && count == 1 && ev[0].tag == 7 && ev[0].events == PS4_NET_EV_OUT,
          "writable socket: one event, tag 7, OUT only (count %d, events 0x%x)", count, count ? ev[0].events : 0);

    int64_t sent = 0;
    ps4_net_host_sendto(sv[1], "x", 1, 0, NULL, 0, &sent);
    r = ps4_net_host_epoll_wait(&ep, ev, 8, ps4_net_host_now_ns() + 100000000LL, &count, &woken);
    CHECK(r == 0 && count == 1 && ev[0].events == (PS4_NET_EV_IN | PS4_NET_EV_OUT),
          "readable and writable: IN|OUT merged in one event (0x%x)", count ? ev[0].events : 0);

    CHECK(ps4_net_host_epoll_set(&ep, sv[0], 7, 0) == 0, "epoll_set with neither IN nor OUT");
    const uint64_t t0 = ps4_os_ticks();
    r = ps4_net_host_epoll_wait(&ep, ev, 8, ps4_net_host_now_ns() + 50000000LL, &count, &woken);
    CHECK(r == 0 && count == 0 && ms_since(t0) >= 49, "it reports nothing and the wait times out (%llu ms)",
          (unsigned long long)ms_since(t0));
    CHECK(ps4_net_host_epoll_remove(&ep, sv[0]) == 0, "epoll_remove of a socket not in the set");

    ps4_net_host_epoll_set(&ep, sv[0], 9, PS4_NET_EV_IN);
    ps4_net_wake_signal(&ep.wake);
    r = ps4_net_host_epoll_wait(&ep, ev, 8, PS4_NET_NO_DEADLINE, &count, &woken);
    CHECK(r == 0 && woken, "the wake handle ends the wait");
    ps4_net_wake_drain(&ep.wake);

    char c;
    int64_t got = 0;
    ps4_net_host_recvfrom(sv[0], &c, 1, 0, NULL, NULL, &got);
    close(sv[1]);
    r = ps4_net_host_epoll_wait(&ep, ev, 8, ps4_net_host_now_ns() + 100000000LL, &count, &woken);
    CHECK(r == 0 && count == 1 && ev[0].tag == 9 && (ev[0].events & PS4_NET_EV_HUP) && (ev[0].events & PS4_NET_EV_IN),
          "peer closed: IN|HUP (0x%x)", count ? ev[0].events : 0);

    // Writing to the closed peer fails with EPIPE instead of killing the process with SIGPIPE.
    r = ps4_net_host_sendto(sv[0], "y", 1, 0, NULL, 0, &sent);
    CHECK(r == ORBIS_NET_EPIPE, "send to a closed peer: EPIPE, no SIGPIPE (result %d)", r);

    ps4_net_host_epoll_destroy(&ep);
    close(sv[0]);
}

int main(void) {
    test_time();
    test_threads();
    test_suspend();
    test_wake();
    test_remove_tree();
    os_test_backtrace_caller();
    test_net_epoll();
    printf("%s: %d failed\n", g_failed ? "FAILED" : "PASSED", g_failed);
    return g_failed ? 1 : 0;
}
