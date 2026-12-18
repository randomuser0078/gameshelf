/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Locks, condition variables, run-once and threads for the NVN layer (runtime/nvn), native on each platform (c3 slice 1, 2026-12-05):
   pthreads on Linux, SRW locks / condition variables / _beginthreadex on Windows. Before, the layer was written against Win32 and built
   on Linux through a stand-in windows.h; that stand-in hid platform differences (a realtime deadline on a monotonic condition variable,
   backslash paths) and silently dropped thread names and priorities. Force-included by tools/build_nvn.py on both platforms.

   Shared locks: on Windows swr_lock_take_shared is a real shared SRW acquire. On Linux every swr_lock is a pthread mutex, so a shared
   acquire is exclusive: condition variables wait on these locks, and a pthread condition variable can only wait on a mutex. Measured
   2026-12-05 (research/c3/c3-notes.md): readers blocked by readers cost ~0.1% of a replay, so real reader-writer locks would gain nothing.
   Code under a shared lock must still be correct when readers really run together, as they do on Windows.

   Thread priorities: Windows applies them. Linux applies them only with NXRT_THREAD_PRIO=1 (a per-thread nice value; raising needs
   CAP_SYS_NICE, so above-normal levels usually stay at normal); off by default until replays show it helps. */
#ifndef SWR_SYNC_H
#define SWR_SYNC_H
#include <stdint.h>
#include <stddef.h>
#include "swr_types.h"   /* Linux: the Win32 type names the shared code writes (c3 slice 3d) */

#define SWR_FOREVER 0xFFFFFFFFu   /* a wait with no time limit (milliseconds) */
/* priority levels for swr_thread_priority */
#define SWR_PRIO_LOWEST  (-2)
#define SWR_PRIO_BELOW   (-1)
#define SWR_PRIO_NORMAL  0
#define SWR_PRIO_ABOVE   1
#define SWR_PRIO_HIGHEST 2

#ifdef _WIN32
#include <windows.h>
#include <process.h>
typedef SRWLOCK swr_lock;
#define SWR_LOCK_INIT SRWLOCK_INIT
static inline void swr_lock_init(swr_lock *l) { InitializeSRWLock(l); }
static inline void swr_lock_take(swr_lock *l) { AcquireSRWLockExclusive(l); }
static inline void swr_lock_drop(swr_lock *l) { ReleaseSRWLockExclusive(l); }
static inline int swr_lock_try(swr_lock *l) { return TryAcquireSRWLockExclusive(l) != 0; }
static inline void swr_lock_take_shared(swr_lock *l) { AcquireSRWLockShared(l); }
static inline void swr_lock_drop_shared(swr_lock *l) { ReleaseSRWLockShared(l); }

typedef CONDITION_VARIABLE swr_cond;
#define SWR_COND_INIT CONDITION_VARIABLE_INIT
static inline void swr_cond_init(swr_cond *c) { InitializeConditionVariable(c); }
static inline void swr_cond_wake(swr_cond *c) { WakeConditionVariable(c); }
static inline void swr_cond_wake_all(swr_cond *c) { WakeAllConditionVariable(c); }
/* the lock is held (exclusively) around the call; 1 when woken (or spuriously), 0 when ms ran out */
static inline int swr_cond_wait(swr_cond *c, swr_lock *l, uint32_t ms) { return SleepConditionVariableSRW(c, l, ms, 0) != 0; }

typedef INIT_ONCE swr_once;
#define SWR_ONCE_INIT INIT_ONCE_STATIC_INIT
static BOOL CALLBACK swr_once_tramp_(PINIT_ONCE o, PVOID fn, PVOID *ctx) { (void)o; (void)ctx; ((void (*)(void))fn)(); return TRUE; }
static inline void swr_once_run(swr_once *o, void (*fn)(void)) { InitOnceExecuteOnce(o, swr_once_tramp_, (PVOID)fn, NULL); }

typedef unsigned (__stdcall *swr_thread_fn)(void *);
typedef struct swr_thread_ swr_thread;   /* a thread HANDLE */
/* stack 0 = the default; NULL when the thread could not start */
static inline swr_thread *swr_thread_start(swr_thread_fn fn, void *arg, size_t stack) { return (swr_thread *)_beginthreadex(NULL, (unsigned)stack, fn, arg, 0, NULL); }
/* 1 when the thread has ended (within ms), 0 if not */
static inline int swr_thread_join(swr_thread *t, uint32_t ms) { return WaitForSingleObject((HANDLE)t, ms) == WAIT_OBJECT_0; }
/* gives the handle back: a running thread runs on (detached) */
static inline void swr_thread_close(swr_thread *t) { if (t) CloseHandle((HANDLE)t); }
static inline void swr_thread_name(const char *n) {
    WCHAR w[64]; int i = 0; for (; n[i] && i < 63; i++) w[i] = (WCHAR)(unsigned char)n[i]; w[i] = 0; SetThreadDescription(GetCurrentThread(), w); }
static inline void swr_thread_priority(int level) {
    static const int p[5] = {THREAD_PRIORITY_LOWEST, THREAD_PRIORITY_BELOW_NORMAL, THREAD_PRIORITY_NORMAL, THREAD_PRIORITY_ABOVE_NORMAL, THREAD_PRIORITY_HIGHEST};
    if (level < -2) level = -2; if (level > 2) level = 2; SetThreadPriority(GetCurrentThread(), p[level + 2]); }

#else   /* Linux */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sched.h>
#ifndef __stdcall
#define __stdcall
#endif
typedef pthread_mutex_t swr_lock;
#define SWR_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline void swr_lock_init(swr_lock *l) { pthread_mutex_init(l, NULL); }
static inline void swr_lock_take(swr_lock *l) { pthread_mutex_lock(l); }
static inline void swr_lock_drop(swr_lock *l) { pthread_mutex_unlock(l); }
static inline int swr_lock_try(swr_lock *l) { return pthread_mutex_trylock(l) == 0; }
static inline void swr_lock_take_shared(swr_lock *l) { pthread_mutex_lock(l); }    /* exclusive on Linux: see the top */
static inline void swr_lock_drop_shared(swr_lock *l) { pthread_mutex_unlock(l); }

typedef pthread_cond_t swr_cond;
/* A statically made condition variable runs on CLOCK_REALTIME, one from swr_cond_init on CLOCK_MONOTONIC; swr_cond_wait names its
   clock (pthread_cond_clockwait), so both wait the time asked. (A realtime deadline given to a monotonic condition variable once lay
   decades ahead: every timed wait waited until woken.) */
#define SWR_COND_INIT PTHREAD_COND_INITIALIZER
static inline void swr_cond_init(swr_cond *c) { pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, CLOCK_MONOTONIC); pthread_cond_init(c, &a); pthread_condattr_destroy(&a); }
static inline void swr_cond_wake(swr_cond *c) { pthread_cond_signal(c); }
static inline void swr_cond_wake_all(swr_cond *c) { pthread_cond_broadcast(c); }
static inline int swr_cond_wait(swr_cond *c, swr_lock *l, uint32_t ms) {
    if (ms == SWR_FOREVER) { pthread_cond_wait(c, l); return 1; }
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_sec += ms / 1000; t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    return pthread_cond_clockwait(c, l, CLOCK_MONOTONIC, &t) != ETIMEDOUT; }

typedef pthread_once_t swr_once;
#define SWR_ONCE_INIT PTHREAD_ONCE_INIT
static inline void swr_once_run(swr_once *o, void (*fn)(void)) { pthread_once(o, fn); }

typedef unsigned (*swr_thread_fn)(void *);
typedef struct swr_thread_ { pthread_t th; int joined; swr_thread_fn fn; void *arg; } swr_thread;
static inline void *swr_sync_tramp_(void *p) { swr_thread *t = (swr_thread *)p; return (void *)(uintptr_t)t->fn(t->arg); }
static inline swr_thread *swr_thread_start(swr_thread_fn fn, void *arg, size_t stack) {
    swr_thread *t = (swr_thread *)calloc(1, sizeof *t); if (!t) return NULL; t->fn = fn; t->arg = arg;
    pthread_attr_t a; pthread_attr_init(&a); if (stack) pthread_attr_setstacksize(&a, stack < 65536 ? 65536 : stack);
    int r = pthread_create(&t->th, &a, swr_sync_tramp_, t); pthread_attr_destroy(&a);
    if (r) { free(t); return NULL; } return t; }
/* The record stays valid while the thread runs (its function and argument live in it): swr_thread_close of a running thread detaches
   it and leaks the few bytes rather than free them under it */
static inline int swr_thread_join(swr_thread *t, uint32_t ms) {
    if (!t) return 0; if (t->joined) return 1;
    if (ms == SWR_FOREVER) { pthread_join(t->th, NULL); t->joined = 1; return 1; }
    struct timespec d; clock_gettime(CLOCK_REALTIME, &d); d.tv_sec += ms / 1000; d.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (d.tv_nsec >= 1000000000L) { d.tv_sec++; d.tv_nsec -= 1000000000L; }
    if (pthread_timedjoin_np(t->th, NULL, &d) == 0) { t->joined = 1; return 1; } return 0; }
static inline void swr_thread_close(swr_thread *t) { if (!t) return; if (t->joined) free(t); else pthread_detach(t->th); }
static inline void swr_thread_name(const char *n) { char b[16]; size_t i = 0; for (; n[i] && i < 15; i++) b[i] = n[i]; b[i] = 0; pthread_setname_np(pthread_self(), b); }
static inline void swr_thread_priority(int level) {
    static int on = -1; if (on < 0) { const char *e = getenv("NXRT_THREAD_PRIO"); on = e && *e == '1'; }
    if (!on) return;
    static const int nice_of[5] = {10, 5, 0, -5, -10};   /* LOWEST .. HIGHEST */
    if (level < -2) level = -2; if (level > 2) level = 2;
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), nice_of[level + 2]);   /* per thread on Linux; a raise without CAP_SYS_NICE fails and stays normal */ }
#endif

/* ---- c3 slice 2: events, sleeps, a per-thread CPU counter, atomics ---- */
/* Atomics: gcc builtins (gcc and mingw-gcc alike) on the variable's own type, full barriers like the Interlocked functions they replace;
   the new value */
#define swr_atomic_inc(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define swr_atomic_dec(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#ifdef _WIN32
/* events: auto-reset (manual 0) or manual-reset */
typedef struct swr_event_ swr_event;   /* an event HANDLE */
static inline swr_event *swr_event_make(int manual, int set) { return (swr_event *)CreateEventW(NULL, manual, set, NULL); }
static inline void swr_event_set(swr_event *e) { SetEvent((HANDLE)e); }
static inline void swr_event_reset(swr_event *e) { ResetEvent((HANDLE)e); }
/* 1 when set (an auto-reset event is then reset), 0 when ms ran out */
static inline int swr_event_wait(swr_event *e, uint32_t ms) { return WaitForSingleObject((HANDLE)e, ms) == WAIT_OBJECT_0; }
static inline void swr_event_free(swr_event *e) { if (e) CloseHandle((HANDLE)e); }
static inline void swr_sleep_ms(uint32_t ms) { Sleep(ms); }   /* the system timer's resolution (timeBeginPeriod) */
static inline void swr_yield(void) { SwitchToThread(); }
/* sub-millisecond sleep: a high-resolution waitable timer per thread (Sleep follows the system timer, 15.6 ms unless raised); 0 if none */
static inline int swr_hr_sleep_ns(uint64_t ns) {
    static __thread HANDLE timer; if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) return 0; LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(ns / 100);
    if (!SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) return 0; WaitForSingleObject(timer, INFINITE); return 1; }
/* this thread's CPU so far: cycles on Windows (QueryThreadCycleTime), ns on Linux; for statistics */
static inline uint64_t swr_thread_cpu(void) { ULONG64 c = 0; QueryThreadCycleTime(GetCurrentThread(), &c); return c; }
#else
typedef struct swr_event_ { pthread_mutex_t m; pthread_cond_t c; int manual, set; } swr_event;
static inline swr_event *swr_event_make(int manual, int set) {
    swr_event *e = (swr_event *)calloc(1, sizeof *e); if (!e) return NULL; e->manual = manual; e->set = set; pthread_mutex_init(&e->m, NULL);
    pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, CLOCK_MONOTONIC); pthread_cond_init(&e->c, &a); pthread_condattr_destroy(&a); return e; }
static inline void swr_event_set(swr_event *e) { pthread_mutex_lock(&e->m); e->set = 1; pthread_cond_broadcast(&e->c); pthread_mutex_unlock(&e->m); }
static inline void swr_event_reset(swr_event *e) { pthread_mutex_lock(&e->m); e->set = 0; pthread_mutex_unlock(&e->m); }
static inline int swr_event_wait(swr_event *e, uint32_t ms) {
    pthread_mutex_lock(&e->m);
    if (ms == SWR_FOREVER) while (!e->set) pthread_cond_wait(&e->c, &e->m);
    else { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_sec += ms / 1000; t.tv_nsec += (long)(ms % 1000) * 1000000L;
           if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
           while (!e->set) if (pthread_cond_timedwait(&e->c, &e->m, &t) == ETIMEDOUT) break; }
    int ok = e->set; if (ok && !e->manual) e->set = 0; pthread_mutex_unlock(&e->m); return ok; }
static inline void swr_event_free(swr_event *e) { if (!e) return; pthread_mutex_destroy(&e->m); pthread_cond_destroy(&e->c); free(e); }
static inline void swr_sleep_ms(uint32_t ms) { struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L}; while (nanosleep(&t, &t) && errno == EINTR) {} }
static inline void swr_yield(void) { sched_yield(); }
static inline int swr_hr_sleep_ns(uint64_t ns) {   /* the monotonic clock to the deadline (as the stand-in's timer did) */
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); uint64_t d = (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec + ns;
    t.tv_sec = (time_t)(d / 1000000000ull); t.tv_nsec = (long)(d % 1000000000ull);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR) {} return 1; }
static inline uint64_t swr_thread_cpu(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
#endif
/* ---- c3 slice 3c: fibers (hle_nvn.c parks a submission at a GPU event wait on one). A fiber has a stack of its own and runs on the thread that
   switches to it; swr_fib_from_thread names the thread's own context first. Its function never returns (switch away instead). Linux: ucontext,
   the stand-in's code moved here as it was; Windows: fibers. */
typedef void (*swr_fib_fn)(void *);
#ifdef _WIN32
typedef struct swr_fib swr_fib;
static inline swr_fib *swr_fib_from_thread(void) { return (swr_fib *)ConvertThreadToFiber(NULL); }
static inline swr_fib *swr_fib_make(size_t stack, swr_fib_fn fn, void *arg) { return (swr_fib *)CreateFiberEx(64 << 10, stack, 0, (LPFIBER_START_ROUTINE)fn, arg); }
static inline void swr_fib_switch(swr_fib *to) { SwitchToFiber(to); }
#else
#include <ucontext.h>
#include <sys/mman.h>
typedef struct swr_fib { ucontext_t uc; swr_fib_fn fn; void *arg; } swr_fib;
static __thread swr_fib *swr_fib_cur_;
static inline swr_fib *swr_fib_from_thread(void) { swr_fib *f = (swr_fib *)calloc(1, sizeof *f); swr_fib_cur_ = f; return f; }
static void swr_fib_start_(unsigned lo, unsigned hi) { swr_fib *f = (swr_fib *)(((uintptr_t)hi << 32) | lo); f->fn(f->arg); for (;;) pause(); }
static inline swr_fib *swr_fib_make(size_t stack, swr_fib_fn fn, void *arg) {
    swr_fib *f = (swr_fib *)calloc(1, sizeof *f); if (!f) return NULL;
    void *st = mmap(NULL, stack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (st == MAP_FAILED || getcontext(&f->uc)) { free(f); return NULL; }
    f->fn = fn; f->arg = arg; f->uc.uc_stack.ss_sp = st; f->uc.uc_stack.ss_size = stack; f->uc.uc_link = NULL;
    makecontext(&f->uc, (void (*)(void))swr_fib_start_, 2, (unsigned)(uintptr_t)f, (unsigned)((uintptr_t)f >> 32));
    return f; }
static inline void swr_fib_switch(swr_fib *to) { swr_fib *from = swr_fib_cur_; swr_fib_cur_ = to; swapcontext(&from->uc, &to->uc); }
#endif
/* ---- c3 slice 3d: the last stand-in calls (Linux: the stand-in's own code, moved here). Thread id (gettid on Linux), a spin-wait pause, setenv,
   the local time in SYSTEMTIME's fields, and the return addresses up the stack. */
#ifdef _WIN32
static inline uint32_t swr_thread_id(void) { return (uint32_t)GetCurrentThreadId(); }
#define swr_cpu_relax() YieldProcessor()
static inline int swr_setenv(const char *n, const char *v) { return SetEnvironmentVariableA(n, v) != 0; }
typedef SYSTEMTIME swr_systime;
static inline void swr_local_time(swr_systime *s) { GetLocalTime(s); }
static inline int swr_backtrace(int skip, int n, void **bt) { return (int)RtlCaptureStackBackTrace((ULONG)skip, (ULONG)n, bt, NULL); }
#else
#include <sys/syscall.h>
#include <execinfo.h>
static inline uint32_t swr_thread_id(void) { static __thread uint32_t t; if (!t) t = (uint32_t)syscall(SYS_gettid); return t; }
#define swr_cpu_relax() __builtin_ia32_pause()
static inline int swr_setenv(const char *n, const char *v) { return (v ? setenv(n, v, 1) : unsetenv(n)) == 0; }
typedef struct { uint16_t wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } swr_systime;
static inline void swr_local_time(swr_systime *s) {
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t); struct tm m; time_t tt = t.tv_sec; localtime_r(&tt, &m);
    s->wYear = (uint16_t)(m.tm_year + 1900); s->wMonth = (uint16_t)(m.tm_mon + 1); s->wDayOfWeek = (uint16_t)m.tm_wday; s->wDay = (uint16_t)m.tm_mday;
    s->wHour = (uint16_t)m.tm_hour; s->wMinute = (uint16_t)m.tm_min; s->wSecond = (uint16_t)m.tm_sec; s->wMilliseconds = (uint16_t)(t.tv_nsec / 1000000); }
static inline int swr_backtrace(int skip, int n, void **bt) {
    void *t[64]; int k = backtrace(t, skip + n < 64 ? skip + n : 64), m = 0; for (int i = skip; i < k; i++) bt[m++] = t[i]; return m; }
#endif
#include "swr_fs.h"   /* c3 slice 3a: paths and files */
#include "swr_sys.h"  /* c3 slice 3b: shared libraries, exit */
#include "swr_mem.h"  /* c3 slice 3c: address space */
#include "swr_cores.h" /* steady frames: a reserved core for the translation thread */
#endif
